// vim: set sw=8 ts=8 et:
#include "arith.h"

#include "expand.h"

typedef struct atok {
        enum { AT_END,
               AT_NUM,
               AT_NAME,
               AT_OP } type;
        intmax_t num;
        const char* nullable name; /* span into the expression text */
        size_t name_len;
        const char* nullable sub; /* NULL = no subscript */
        size_t sub_len;
        char op[4];
} atok;

typedef struct ap {
        shell* nonnull sh;
        const char* nonnull p;
        atok t;
        int err;
        int depth;
        int noeval;
        const char* nullable err_name; /* err == 5: the unbound variable */
        size_t err_name_len;
} ap;

typedef struct aval {
        intmax_t val;
        int lval;
        var* nullable v;
        int is_assoc;
        char* nullable key;
        int has_idx;
        intmax_t idx;
        const char* nullable name; /* pending lvalue name when v is unset */
        size_t name_len;
        int unset; /* read of a variable that does not exist (nounset) */
} aval;

static intmax_t a_comma(ap* nonnull a);
static aval a_assign(ap* nonnull a);
static aval a_ternary(ap* nonnull a);
static intmax_t arith_depth(shell* nonnull sh, const char* nonnull expr, int depth, int* nullable err);

static int digit_val(int c)
{
        if (c >= '0' && c <= '9')
                return c - '0';
        if (c >= 'a' && c <= 'z')
                return c - 'a' + 10;
        if (c >= 'A' && c <= 'Z')
                return c - 'A' + 36;
        if (c == '@')
                return 62;
        if (c == '_')
                return 63;
        return -1;
}

static void a_next(ap* nonnull a)
{
        while (*a->p == ' ' || *a->p == '\t' || *a->p == '\n')
                a->p++;
        a->t.name = NULL;
        a->t.name_len = 0;
        a->t.sub = NULL;
        a->t.sub_len = 0;
        a->t.op[0] = 0;

        char c = *a->p;
        if (!c) {
                a->t.type = AT_END;
                return;
        }

        /* allow $name / ${name} inside arithmetic */
        if (c == '$' && a->p[1]) {
                a->p++;
                if (*a->p == '{') {
                        const char* nonnull q = a->p + 1;
                        const char* nonnull ns = q;
                        while (*q && *q != '}')
                                q++;
                        a->t.name = ns;
                        a->t.name_len = (size_t)(q - ns);
                        if (*q == '}')
                                q++;
                        a->p = q;
                        a->t.type = AT_NAME;
                        return;
                }
                c = *a->p;
        }

        if (isdigit((unsigned char)c)) {
                const char* nonnull q = a->p;
                intmax_t v = 0;
                /* base#digits */
                const char* nonnull r = q;
                intmax_t base = 0;
                while (isdigit((unsigned char)*r))
                        base = (intmax_t)((uintmax_t)base * 10 + (uintmax_t)(*r++ - '0'));
                if (*r == '#' && r > q) {
                        /* validate the base like bash (C integer constant) */
                        char bbuf[32];
                        size_t blen = (size_t)(r - q);
                        if (blen >= sizeof(bbuf))
                                blen = sizeof(bbuf) - 1;
                        memcpy(bbuf, q, blen);
                        bbuf[blen] = '\0';
                        char* nullable bend = NULL;
                        errno = 0;
                        long bv = strtol(bbuf, &bend, 0);
                        if (errno || !bend || *bend || bv < 2 || bv > 64)
                                a->err = 1;
                        base = bv;
                        r++;
                        int any = 0;
                        while (isalnum((unsigned char)*r) || *r == '@' || *r == '_') {
                                int d = digit_val((unsigned char)*r);
                                /* base <= 36: letters are case-insensitive */
                                if (base <= 36 && *r >= 'A' && *r <= 'Z')
                                        d = *r - 'A' + 10;
                                if (d < 0 || d >= base) {
                                        a->err = 1;
                                        break;
                                }
                                v = (intmax_t)((uintmax_t)v * (uintmax_t)base + (uintmax_t)d);
                                any = 1;
                                r++;
                        }
                        if (!any)
                                a->err = 1;
                        a->p = r;
                        a->t.type = AT_NUM;
                        a->t.num = v;
                        return;
                }
                if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) {
                        q += 2;
                        while (isxdigit((unsigned char)*q)) {
                                v = (intmax_t)((uintmax_t)v * 16 + (uintmax_t)(isdigit((unsigned char)*q)
                                                                                   ? *q - '0'
                                                                                   : tolower((unsigned char)*q) - 'a' + 10));
                                q++;
                        }
                } else if (q[0] == '0' && isdigit((unsigned char)q[1])) {
                        q++;
                        while (isdigit((unsigned char)*q)) {
                                if (*q > '7')
                                        a->err = 1;
                                v = (intmax_t)((uintmax_t)v * 8 + (uintmax_t)(*q - '0'));
                                q++;
                        }
                } else {
                        while (isdigit((unsigned char)*q)) {
                                v = (intmax_t)((uintmax_t)v * 10 + (uintmax_t)(*q - '0'));
                                q++;
                        }
                }
                a->p = q;
                a->t.type = AT_NUM;
                a->t.num = v;
                return;
        }

        if (isalpha((unsigned char)c) || c == '_') {
                const char* nonnull ns = a->p;
                while (isalnum((unsigned char)*a->p) || *a->p == '_')
                        a->p++;
                a->t.name = ns;
                a->t.name_len = (size_t)(a->p - ns);
                if (*a->p == '[') {
                        const char* nonnull start = a->p + 1;
                        const char* nonnull q = start;
                        int depth = 0;
                        while (*q) {
                                if (*q == '\\' && q[1]) {
                                        q += 2;
                                        continue;
                                }
                                if (*q == '\'' || *q == '"') {
                                        char quote = *q++;
                                        while (*q && *q != quote)
                                                q++;
                                        if (*q)
                                                q++;
                                        continue;
                                }
                                if (*q == '[')
                                        depth++;
                                else if (*q == ']') {
                                        if (depth == 0)
                                                break;
                                        depth--;
                                }
                                q++;
                        }
                        a->t.sub = start;
                        a->t.sub_len = (size_t)(q - start);
                        if (*q == ']')
                                q++;
                        a->p = q;
                }
                a->t.type = AT_NAME;
                return;
        }

        static const char* nonnull const ops[] = {
            "<<=", ">>=", "**=", "&&", "||", "==", "!=", "<=", ">=", "<<", ">>",
            "++", "--", "**", "+=", "-=", "*=", "/=", "%=", "&=", "^=", "|=",
            "=", "+", "-", "*", "/", "%", "!", "~", "^", "&", "|", "<", ">",
            "?", ":", ",", "(", ")", "[", "]", NULL};
        for (size_t i = 0; ops[i]; i++) {
                if (ops[i][0] != a->p[0])
                        continue;
                size_t n = strlen(ops[i]);
                if (strncmp(a->p, ops[i], n) == 0) {
                        memcpy(a->t.op, ops[i], n + 1);
                        a->p += n;
                        a->t.type = AT_OP;
                        return;
                }
        }
        a->err = 1;
        a->p++;
        a->t.type = AT_END;
}

static int a_is_op(ap* nonnull a, const char* nonnull op)
{
        if (a->t.type != AT_OP)
                return 0;
        if (a->t.op[0] != op[0] || a->t.op[1] != op[1])
                return 0;
        return op[1] == 0 || a->t.op[2] == op[2];
}

static void a_expect_op(ap* nonnull a, const char* nonnull op)
{
        if (!a_is_op(a, op)) {
                a->err = 1;
                return;
        }
        a_next(a);
}

/* ---- values ---- */

static intmax_t eval_str(ap* nonnull a, const char* nullable s, int depth)
{
        if (!s || !*s)
                return 0;
        if (depth > 256) { /* recursion guard for self-referential values */
                a->err = 1;
                return 0;
        }
        int err = 0;
        intmax_t v = arith_depth(a->sh, s, depth, &err);
        if (err)
                a->err = 1;
        return v;
}

static intmax_t elem_value(ap* nonnull a, var* nullable v, int has_idx, intmax_t idx, int is_assoc, const char* nullable key, int depth)
{
        if (!v)
                return 0;
        char* nullable s = NULL;
        if (is_assoc) {
                s = var_assoc_get(v, key);
        } else if (has_idx && !(v->attrs & (V_ARRAY | V_ASSOC))) {
                if (idx == 0)
                        s = v->value;
        } else if (has_idx || (v->attrs & V_ARRAY)) {
                if (has_idx && idx < 0) {
                        intmax_t max = (v->attrs & (V_ARRAY | V_ASSOC)) ? var_array_max(v) : -1;
                        if (idx + max + 1 < 0)
                                warnx_("%s: bad array subscript", v->name);
                }
                s = var_array_get(v, idx);
        } else if (v->attrs & V_ASSOC) {
                s = var_assoc_get(v, "0");
        } else {
                s = v->value;
        }
        return eval_str(a, s, depth + 1);
}

/* nounset: reading an unset variable for its value is fatal. An assignment
 * target clears UNSET before this is reached. */
static void a_check_unset(ap* nonnull a, aval* nonnull v)
{
        if (!a->sh->opts.nounset || !v->unset)
                return;
        if (!a->err) {
                a->err = 5;
                a->err_name = v->name;
                a->err_name_len = v->name_len;
        }
        v->unset = 0;
}

static void assign_lval(ap* nonnull a, aval* nonnull l, intmax_t val)
{
        if (a->noeval)
                return;
        /* a negative subscript out of range does not create the variable */
        if (!l->v && l->name && l->has_idx && !l->is_assoc && l->idx < 0) {
                warnx_("%.*s[%jd]: bad array subscript", (int)l->name_len, l->name, l->idx);
                return;
        }
        if (!l->v && l->name) {
                char nbuf[256];
                size_t n = l->name_len < sizeof(nbuf) - 1 ? l->name_len
                                                          : sizeof(nbuf) - 1;
                memcpy(nbuf, l->name, n);
                nbuf[n] = 0;
                l->v = var_set(a->sh->scope, nbuf);
        }
        var* nullable v = l->v;
        if (!v)
                return;
        if (v->attrs & V_READONLY) {
                warnx_("%s: readonly variable", v->name);
                if (!a->err)
                        a->err = 4; /* already reported */
                return;
        }
        char buf[32];
        snprintf(buf, sizeof(buf), "%jd", val);
        if (l->is_assoc) {
                var_assoc_set(v, l->key, buf);
        } else if (l->has_idx || (v->attrs & (V_ARRAY | V_ASSOC))) {
                /* a subscripted assignment always makes an array (bash) */
                intmax_t i = l->idx;
                if (i < 0) {
                        /* a scalar still has element 0 for writes (bash) */
                        intmax_t max = (v->attrs & (V_ARRAY | V_ASSOC)) ? var_array_max(v) : 0;
                        i += max + 1;
                }
                if (i < 0)
                        return; /* the read of the element already warned */
                if (!(v->attrs & (V_ARRAY | V_ASSOC)) && !l->has_idx) {
                        /* plain assignment to a scalar */
                        free(v->value);
                        v->value = xstrdup(buf);
                } else if (v->attrs & V_ASSOC) {
                        /* no subscript on an associative variable: key "0" */
                        var_assoc_set(v, l->has_idx ? buf : "0", buf);
                } else {
                        /* an explicit subscript always makes an array (bash) */
                        var_array_set(v, (size_t)i, buf);
                }
        } else {
                free(v->value);
                v->value = xstrdup(buf);
        }
}

/* ---- grammar ---- */

static aval a_primary(ap* nonnull a)
{
        aval r = {0};
        if (a->t.type == AT_NUM) {
                r.val = a->t.num;
                a_next(a);
                return r;
        }
        if (a->t.type == AT_NAME) {
                char name[256];
                char sub[512];
                int has_sub = a->t.sub != NULL;
                size_t nl = a->t.name_len < sizeof(name) - 1 ? a->t.name_len
                                                             : sizeof(name) - 1;
                if (nl != a->t.name_len)
                        a->err = 1; /* truncated name would hit the wrong variable */
                memcpy(name, a->t.name, nl);
                name[nl] = 0;
                if (has_sub) {
                        size_t sl = a->t.sub_len < sizeof(sub) - 1 ? a->t.sub_len
                                                                   : sizeof(sub) - 1;
                        if (sl != a->t.sub_len)
                                a->err = 1;
                        memcpy(sub, a->t.sub, sl);
                        sub[sl] = 0;
                } else {
                        sub[0] = 0;
                }
                const char* nonnull name_span = a->t.name;
                size_t name_span_len = a->t.name_len;
                a_next(a);
                /* dynamic even if an environment variable of that name
                 * exists (bash) */
                if (!has_sub && !strcmp(name, "LINENO")) {
                        r.val = a->sh->ps.trap_lineno > 0 ? a->sh->ps.trap_lineno
                                                          : a->sh->ps.current_line;
                        return r;
                }
                var* nullable v = var_find(a->sh->scope, name);
                if (has_sub) {
                        if (v && (v->attrs & V_ASSOC)) {
                                r.lval = 1;
                                r.v = v;
                                r.is_assoc = 1;
                                r.key = xstrdup(sub);
                                r.val = elem_value(a, v, 0, 0, 1, sub, a->depth);
                                return r;
                        }
                        int err = 0;
                        char* nonnull subexp = expand_to_string(a->sh, sub);
                        intmax_t idx = arith_depth(a->sh, subexp, a->depth + 1, &err);
                        free(subexp);
                        if (err)
                                a->err = 1;
                        r.has_idx = 1;
                        r.idx = idx;
                        if (!v) {
                                /* do not create on plain reference; only on assignment */
                                r.lval = 1;
                                r.name = name_span;
                                r.name_len = name_span_len;
                                r.val = 0;
                                r.unset = !a->noeval;
                                return r;
                        }
                        r.lval = 1;
                        r.v = v;
                        r.val = elem_value(a, v, 1, idx, 0, NULL, a->depth);
                        return r;
                }
                if (!v) {
                        if (!strcmp(name, "RANDOM")) {
                                a->sh->rand_state = a->sh->rand_state * 1103515245u + 12345u;
                                r.val = (a->sh->rand_state >> 16) & 0x7fff;
                                return r;
                        }
                        if (!strcmp(name, "SECONDS")) {
                                r.val = (intmax_t)(time(NULL) - a->sh->start_time);
                                return r;
                        }
                        if (!strcmp(name, "UID")) {
                                r.val = getuid();
                                return r;
                        }
                        if (!strcmp(name, "EUID")) {
                                r.val = geteuid();
                                return r;
                        }
                        if (!strcmp(name, "PPID")) {
                                r.val = getppid();
                                return r;
                        }
                        if (!strcmp(name, "BASHPID")) {
                                r.val = getpid();
                                return r;
                        }
                        /* unset variable: plain reference is 0 and does not create it */
                        r.lval = 1;
                        r.name = name_span;
                        r.name_len = name_span_len;
                        r.val = 0;
                        r.unset = !a->noeval;
                        return r;
                }
                r.lval = 1;
                r.v = v;
                r.val = elem_value(a, v, 0, 0, 0, NULL, a->depth);
                return r;
        }
        if (a_is_op(a, "(")) {
                a_next(a);
                intmax_t v = a_comma(a);
                a_expect_op(a, ")");
                r.val = v;
                return r;
        }
        a->err = 1;
        return r;
}

static aval a_postfix(ap* nonnull a)
{
        aval v = a_primary(a);
        while (a_is_op(a, "++") || a_is_op(a, "--")) {
                int inc = a->t.op[0] == '+';
                a_next(a);
                if (!v.lval)
                        a->err = 1;
                a_check_unset(a, &v);
                intmax_t old = v.val;
                assign_lval(a, &v, old + (inc ? 1 : -1));
                v.val = old;
                v.lval = 0;
        }
        return v;
}

static aval a_unary(ap* nonnull a);

/* ---- binary operators: precedence climbing ---- */

static int binop_prec(const char* nonnull op)
{
        if (op[2])
                return 0; /* only the compound assignments <<= >>= **= are 3 chars */
        char c0 = op[0], c1 = op[1];
        if (c1 == '=' && strchr("+-*/%&^|", c0))
                return 0; /* += -= ... are assignments, not binary ops */
        switch (c0) {
        case '|':
                return c1 == '|' ? 1 : 3;
        case '&':
                return c1 == '&' ? 2 : 5;
        case '^':
                return 4;
        case '=':
                return c1 == '=' ? 6 : 0;
        case '!':
                return c1 == '=' ? 6 : 0;
        case '<':
                return c1 == '<' ? 8 : 7;
        case '>':
                return c1 == '>' ? 8 : 7;
        case '+':
                return 9;
        case '-':
                return 9;
        case '*':
                return c1 == '*' ? 11 : 10;
        case '/':
                return 10;
        case '%':
                return 10;
        default:
                return 0;
        }
}

static intmax_t ipow(intmax_t b, intmax_t e)
{
        if (e < 0)
                return 0;
        intmax_t r = 1;
        while (e) {
                if (e & 1)
                        r = (intmax_t)((uintmax_t)r * (uintmax_t)b);
                b = (intmax_t)((uintmax_t)b * (uintmax_t)b);
                e >>= 1;
        }
        return r;
}

/* shift count the way the hardware/bash does: only the low bits count.
 * Masking keeps the C operation defined for negative or huge counts. */
static unsigned shift_count(intmax_t n)
{
        return (unsigned)n & (unsigned)(sizeof(intmax_t) * CHAR_BIT - 1);
}

static intmax_t shift_left(intmax_t l, intmax_t r)
{
        return (intmax_t)((uintmax_t)l << shift_count(r));
}

static intmax_t shift_right(intmax_t l, intmax_t r)
{
        return l >> shift_count(r);
}

static intmax_t binop_apply(ap* nonnull a, char c0, char c1, intmax_t l, intmax_t r)
{
        switch (c0) {
        case '*':
                if (c1 == '*') {
                        if (r < 0) {
                                if (!a->err)
                                        a->err = 1;
                                return 0;
                        }
                        return ipow(l, r);
                }
                return (intmax_t)((uintmax_t)l * (uintmax_t)r);
        case '/':
                if (r == 0) {
                        if (!a->err && !a->noeval)
                                a->err = 2;
                        return 0;
                }
                if (l == INTMAX_MIN && r == -1)
                        return INTMAX_MIN; /* avoid SIGFPE; bash wraps */
                return l / r;
        case '%':
                if (r == 0) {
                        if (!a->err && !a->noeval)
                                a->err = 2;
                        return 0;
                }
                if (l == INTMAX_MIN && r == -1)
                        return 0; /* bash: INTMAX_MIN % -1 == 0 */
                return l % r;
        case '+':
                return (intmax_t)((uintmax_t)l + (uintmax_t)r);
        case '-':
                return (intmax_t)((uintmax_t)l - (uintmax_t)r);
        case '<':
                if (c1 == '<')
                        return shift_left(l, r);
                return c1 == '=' ? l <= r : l < r;
        case '>':
                if (c1 == '>')
                        return shift_right(l, r);
                return c1 == '=' ? l >= r : l > r;
        case '=':
                return l == r;
        case '!':
                return l != r;
        case '&':
                return c1 == '&' ? (l && r) : (l & r);
        case '^':
                return l ^ r;
        case '|':
                return c1 == '|' ? (l || r) : (l | r);
        default:
                return 0;
        }
}

static aval a_unary(ap* nonnull a)
{
        if (a_is_op(a, "!")) {
                a_next(a);
                aval v = a_unary(a);
                return (aval){.val = !v.val, .unset = v.unset};
        }
        if (a_is_op(a, "~")) {
                a_next(a);
                aval v = a_unary(a);
                return (aval){.val = ~v.val, .unset = v.unset};
        }
        if (a_is_op(a, "+")) {
                a_next(a);
                return a_unary(a);
        }
        if (a_is_op(a, "-")) {
                a_next(a);
                aval v = a_unary(a);
                return (aval){.val = (intmax_t)(0 - (uintmax_t)v.val), .unset = v.unset};
        }
        if (a_is_op(a, "++") || a_is_op(a, "--")) {
                int inc = a->t.op[0] == '+';
                a_next(a);
                aval v = a_unary(a);
                if (!v.lval)
                        a->err = 1;
                a_check_unset(a, &v);
                intmax_t nv = v.val + (inc ? 1 : -1);
                assign_lval(a, &v, nv);
                return (aval){.val = nv};
        }
        return a_postfix(a);
}

static aval a_binary(ap* nonnull a, int min_prec)
{
        aval l = a_unary(a);
        for (;;) {
                if (a->t.type != AT_OP)
                        break;
                char c0 = a->t.op[0], c1 = a->t.op[1];
                int prec = binop_prec(a->t.op);
                if (!prec || prec < min_prec)
                        break;
                int right = c0 == '*' && c1 == '*';
                a_next(a);
                if ((c0 == '&' && c1 == '&') || (c0 == '|' && c1 == '|')) {
                        a_check_unset(a, &l);
                        int skip = c0 == '&' ? !l.val : l.val;
                        if (skip && !a->noeval) {
                                a->noeval = 1;
                                a_binary(a, prec + 1);
                                a->noeval = 0;
                                l.val = c0 == '|' ? 1 : 0;
                        } else {
                                aval r = a_binary(a, prec + 1);
                                a_check_unset(a, &r);
                                l.val = c0 == '&' ? (l.val && r.val)
                                                  : (l.val || r.val);
                        }
                } else {
                        aval r = a_binary(a, prec + (right ? 0 : 1));
                        a_check_unset(a, &l);
                        a_check_unset(a, &r);
                        l.val = binop_apply(a, c0, c1, l.val, r.val);
                }
                l.lval = 0;
        }
        return l;
}

static aval a_ternary(ap* nonnull a)
{
        aval c = a_binary(a, 1);
        if (!a_is_op(a, "?"))
                return c;
        a_check_unset(a, &c); /* the condition is read */
        a_next(a);
        if (c.val && !a->noeval) {
                aval m = a_assign(a);
                a_expect_op(a, ":");
                int saved = a->noeval;
                a->noeval = 1;
                a_ternary(a);
                a->noeval = saved;
                m.lval = 0; /* the result of ?: is not an lvalue */
                return m;
        }
        int saved = a->noeval;
        a->noeval = 1;
        a_assign(a);
        a->noeval = saved;
        a_expect_op(a, ":");
        aval e = a_ternary(a);
        e.lval = 0;
        return e;
}

static int is_assign_op(const char* nonnull op)
{
        static const char* nonnull const ops[] = {
            "=", "+=", "-=", "*=", "/=", "%=", "<<=", ">>=", "&=", "^=", "|=", "**=", NULL};
        for (int i = 0; ops[i]; i++)
                if (!strcmp(op, ops[i]))
                        return 1;
        return 0;
}

static aval a_assign(ap* nonnull a)
{
        aval l = a_ternary(a);
        if (a->t.type == AT_OP && is_assign_op(a->t.op)) {
                char op[4];
                snprintf(op, sizeof(op), "%s", a->t.op);
                a_next(a);
                aval r = a_assign(a);
                if (!strcmp(op, "=")) {
                        l.unset = 0; /* the target is assigned, not read */
                        a_check_unset(a, &r);
                } else {
                        a_check_unset(a, &l);
                        a_check_unset(a, &r);
                }
                intmax_t nv;
                if (!strcmp(op, "=")) {
                        nv = r.val;
                } else if (!strcmp(op, "+=")) {
                        nv = (intmax_t)((uintmax_t)l.val + (uintmax_t)r.val);
                } else if (!strcmp(op, "-=")) {
                        nv = (intmax_t)((uintmax_t)l.val - (uintmax_t)r.val);
                } else if (!strcmp(op, "*=")) {
                        nv = (intmax_t)((uintmax_t)l.val * (uintmax_t)r.val);
                } else if (!strcmp(op, "/=")) {
                        if (r.val == 0) {
                                if (!a->err && !a->noeval)
                                        a->err = 2; /* division by 0 */
                                nv = 0;
                        } else if (l.val == INTMAX_MIN && r.val == -1) {
                                nv = INTMAX_MIN; /* avoid SIGFPE; bash wraps */
                        } else {
                                nv = l.val / r.val;
                        }
                } else if (!strcmp(op, "%=")) {
                        if (r.val == 0) {
                                if (!a->err && !a->noeval)
                                        a->err = 2; /* division by 0 */
                                nv = 0;
                        } else if (l.val == INTMAX_MIN && r.val == -1) {
                                nv = 0; /* bash: INTMAX_MIN % -1 == 0 */
                        } else {
                                nv = l.val % r.val;
                        }
                } else if (!strcmp(op, "<<=")) {
                        nv = shift_left(l.val, r.val);
                } else if (!strcmp(op, ">>=")) {
                        nv = shift_right(l.val, r.val);
                } else if (!strcmp(op, "&=")) {
                        nv = l.val & r.val;
                } else if (!strcmp(op, "^=")) {
                        nv = l.val ^ r.val;
                } else if (!strcmp(op, "|=")) {
                        nv = l.val | r.val;
                } else {
                        nv = ipow(l.val, r.val);
                }
                if (!l.lval) {
                        a->err = 3; /* assignment to non-variable: fatal */
                        return l;
                }
                if (a->err) {
                        /* a failed RHS must not be assigned (bash) */
                        l.lval = 0;
                        return l;
                }
                assign_lval(a, &l, nv);
                l.val = nv;
                l.lval = 0;
        }
        return l;
}

static intmax_t a_comma(ap* nonnull a)
{
        aval v = a_assign(a);
        while (a_is_op(a, ",")) {
                a_check_unset(a, &v); /* a discarded expression is still evaluated */
                a_next(a);
                v = a_assign(a);
        }
        a_check_unset(a, &v);
        return v.val;
}

static intmax_t arith_depth(shell* nonnull sh, const char* nonnull expr, int depth, int* nullable err)
{
        ap a = {.sh = sh, .p = expr, .depth = depth};
        a_next(&a);
        if (a.t.type == AT_END) {
                /* empty expression is 0, but an invalid leading character
                 * is a syntax error */
                if (err)
                        *err = a.err;
                return 0;
        }
        intmax_t v = a_comma(&a);
        if (a.t.type != AT_END && a.err != 5)
                a.err = 1;
        if (a.err == 5)
                sh_error(sh, 1, "%.*s: unbound variable", (int)a.err_name_len,
                         a.err_name ? a.err_name : "");
        if (err)
                *err = a.err;
        return v;
}

intmax_t arith_eval(shell* nonnull sh, const char* nonnull expr, int* nullable err)
{
        int e = 0;
        intmax_t v = arith_depth(sh, expr, 0, &e);
        if (err)
                *err = e;
        return v;
}
