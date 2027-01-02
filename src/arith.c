// vim: set sw=8 ts=8 et:
#include "arith.h"

#include "builtins.h"
#include "exec.h"
#include "expand.h"

static intmax_t a_comma(ap* nonnull a);

static aval a_assign(ap* nonnull a);

static aval a_ternary(ap* nonnull a);

static intmax_t arith_depth(shell* nonnull sh, const char* nonnull expr, int depth, int* nullable err, int expanded);

static aval a_unary(ap* nonnull a);

static int is_assign_op(const char* nonnull op);

/* ASCII classification: bash tokenizes arithmetic as ASCII, and the ctype
 * macros cost a function call per character. */
static int a_isdigit(unsigned char c)
{
        return c >= '0' && c <= '9';
}

static int a_isalpha(unsigned char c)
{
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static int a_isalnum(unsigned char c)
{
        return a_isdigit(c) || a_isalpha(c);
}

static int a_isxdigit(unsigned char c)
{
        return a_isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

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

/* Match the operator at p; copy it into op and return its length (0 = none).
 * Mirrors the old table order: two-char forms win over one-char prefixes. */
static int a_op_match(const char* nonnull p, char op[4])
{
        int n;
        switch (p[0]) {
        case '<':
                n = p[1] == '<' ? (p[2] == '=' ? 3 : 2) : p[1] == '=' ? 2
                                                                      : 1;
                break;
        case '>':
                n = p[1] == '>' ? (p[2] == '=' ? 3 : 2) : p[1] == '=' ? 2
                                                                      : 1;
                break;
        case '*':
                n = p[1] == '*' ? (p[2] == '=' ? 3 : 2) : p[1] == '=' ? 2
                                                                      : 1;
                break;
        case '&':
        case '|':
        case '+':
        case '-':
                n = p[1] == p[0] ? 2 : p[1] == '=' ? 2
                                                   : 1;
                break;
        case '=':
        case '!':
                n = p[1] == '=' ? 2 : 1;
                break;
        case '/':
        case '%':
        case '^':
                n = p[1] == '=' ? 2 : 1;
                break;
        case '~':
        case '?':
        case ':':
        case ',':
        case '(':
        case ')':
        case '[':
        case ']':
                n = 1;
                break;
        default:
                return 0;
        }
        memset(op, 0, 4);
        memcpy(op, p, (size_t)n);
        return n;
}

/* base#digits: rare path kept out of a_next so its hot frame needs no
 * stack-protector array. R points at the '#'. */
static __attribute__((noinline)) void a_base_num(ap* nonnull a, const char* nonnull q,
                                                 const char* nonnull r)
{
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
        intmax_t base = bv;
        r++;
        intmax_t v = 0;
        int any = 0;
        while (a_isalnum((unsigned char)*r) || *r == '@' || *r == '_') {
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
}

static void a_next(ap* nonnull a)
{
        while (*a->p == ' ' || *a->p == '\t' || *a->p == '\n')
                a->p++;

        char c = *a->p;
        if (!c) {
                a->t.type = AT_END;
                return;
        }

        if (a_isdigit((unsigned char)c)) {
                const char* nonnull q = a->p;
                intmax_t v = 0;
                /* one scan: decimal value and end of the digit run */
                const char* nonnull r = q;
                while (a_isdigit((unsigned char)*r)) {
                        v = (intmax_t)((uintmax_t)v * 10 + (uintmax_t)(*r - '0'));
                        r++;
                }
                /* base#digits */
                if (*r == '#' && r > q) {
                        a_base_num(a, q, r);
                        return;
                }
                if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) {
                        q += 2;
                        v = 0;
                        while (a_isxdigit((unsigned char)*q)) {
                                v = (intmax_t)((uintmax_t)v * 16 + (uintmax_t)(a_isdigit((unsigned char)*q)
                                                                                   ? *q - '0'
                                                                                   : (*q | 0x20) - 'a' + 10));
                                q++;
                        }
                } else if (q[0] == '0' && a_isdigit((unsigned char)q[1])) {
                        q++;
                        v = 0;
                        while (a_isdigit((unsigned char)*q)) {
                                if (*q > '7')
                                        a->err = 1;
                                v = (intmax_t)((uintmax_t)v * 8 + (uintmax_t)(*q - '0'));
                                q++;
                        }
                } else {
                        q = r; /* plain decimal: already accumulated */
                }
                a->p = q;
                a->t.type = AT_NUM;
                a->t.num = v;
                return;
        }

        if (a_isalpha((unsigned char)c) || c == '_') {
                const char* nonnull ns = a->p;
                while (a_isalnum((unsigned char)*a->p) || *a->p == '_')
                        a->p++;
                a->t.name = ns;
                a->t.name_len = (size_t)(a->p - ns);
                a->t.sub = NULL;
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

        int n = a_op_match(a->p, a->t.op);
        if (n) {
                /* ++/-- only tokenize as inc/dec after a name, or when
                 * prefixing a name; otherwise bash parses + + / - - */
                if (n == 2 && a->t.op[1] == a->t.op[0] &&
                    (a->t.op[0] == '+' || a->t.op[0] == '-')) {
                        int incdec = a->t.type == AT_NAME;
                        if (!incdec) {
                                const char* nonnull xp = a->p + 2;
                                while (*xp == ' ' || *xp == '\t' || *xp == '\n')
                                        xp++;
                                incdec = a_isalpha((unsigned char)*xp) || *xp == '_';
                        }
                        if (!incdec) {
                                n = 1;
                                a->t.op[1] = 0;
                        }
                }
                a->p += n;
                a->t.type = AT_OP;
                return;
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

#define ARITH_REC_MAX 512

static int a_enter(ap* nonnull a)
{
        if (a->rec >= ARITH_REC_MAX) {
                if (!a->err)
                        a->err = 1;
                a->p += strlen(a->p);
                a_next(a);
                return 0;
        }
        a->rec++;
        return 1;
}

static void a_leave(ap* nonnull a)
{
        if (a->rec > 0)
                a->rec--;
}

/* ---- values ---- */

/* A plain decimal integer (no leading zero, so no octal reinterpretation)
 * evaluates to itself; skip the full recursive parse for it. */
static int simple_dec(const char* nonnull s, intmax_t* nonnull out)
{
        if (s[0] == '0' && s[1] == 0) {
                *out = 0;
                return 1;
        }
        if (s[0] < '1' || s[0] > '9')
                return 0;
        uintmax_t v = 0;
        for (const char* p = s; *p; p++) {
                if (*p < '0' || *p > '9')
                        return 0;
                v = v * 10 + (uintmax_t)(*p - '0');
        }
        *out = (intmax_t)v;
        return 1;
}

static intmax_t eval_str(ap* nonnull a, const char* nullable s, int depth)
{
        if (!s || !*s || a->noeval)
                return 0;
        intmax_t simple;
        if (simple_dec(s, &simple))
                return simple;
        if (depth > 256) { /* recursion guard for self-referential values */
                if (!a->err)
                        a->err = 7;
                return 0;
        }
        int err = 0;
        intmax_t v = arith_depth(a->sh, s, depth, &err, a->expanded);
        if (err && !a->err)
                a->err = err;
        return v;
}

/* Evaluate an indexed-array subscript. With array_expand_once and an
 * already-expanded expression (let), bash does not word-expand it again. */
static intmax_t eval_subscript(ap* nonnull a, const char* nonnull sub, int* nonnull err)
{
        *err = 0;
        if (a->depth >= 256) {
                a->err = 1;
                return 0;
        }
        int noexp = a->expanded &&
                    (shell_shopt_on(a->sh, "array_expand_once") ||
                     shell_shopt_on(a->sh, "assoc_expand_once"));
        char* nullable subexp = noexp ? NULL : expand_arith_string(a->sh, sub);
        intmax_t idx = arith_depth(a->sh, subexp ? subexp : sub, a->depth + 1, err, 0);
        free(subexp);
        return idx;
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
                        if (max < INTMAX_MAX && idx < -(max + 1))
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

/* Format V as decimal into BUF (32 bytes); returns the first character. */
static char* nonnull a_itoa(intmax_t v, char buf[32])
{
        uintmax_t u = v < 0 ? 0 - (uintmax_t)v : (uintmax_t)v;
        char* p = buf + 32;
        *--p = 0;
        do {
                *--p = (char)('0' + (int)(u % 10));
                u /= 10;
        } while (u);
        if (v < 0)
                *--p = '-';
        return p;
}

/* Store BUF in V, reusing the old buffer when it is large enough. */
static void a_store(var* nonnull v, const char* nonnull buf)
{
        size_t need = strlen(buf);
        if (v->value && strlen(v->value) >= need)
                memcpy(v->value, buf, need + 1);
        else {
                free(v->value);
                v->value = xstrdup(buf);
        }
}

static void assign_lval(ap* nonnull a, aval* nonnull l, intmax_t val)
{
        if (a->noeval)
                return;
        if (l->bad_sub) {
                warnx_("`%.*s[]': not a valid identifier", (int)l->name_len, l->name);
                return;
        }
        if (l->defer_idx) {
                l->defer_idx = 0;
                char* nonnull sub = xstrndup(l->sub, l->sub_len);
                int err = 0;
                l->idx = eval_subscript(a, sub, &err);
                free(sub);
                if (err) {
                        a->err = 6; /* subscript error is fatal to this command */
                        return;
                }
        }
        /* a negative subscript out of range does not create the variable */
        if (!l->v && l->name && l->has_idx && !l->is_assoc && l->idx < 0) {
                warnx_("%.*s[%jd]: bad array subscript", (int)l->name_len, l->name, l->idx);
                return;
        }
        var* nullable v = l->v;
        if (l->name) {
                char nbuf[256];
                size_t n = l->name_len < sizeof(nbuf) - 1 ? l->name_len
                                                          : sizeof(nbuf) - 1;
                memcpy(nbuf, l->name, n);
                nbuf[n] = 0;
                if (sh_var_noassign(a->sh, nbuf)) {
                        if (!a->err)
                                a->err = 4;
                        return;
                }
                /* the RHS may have unset or rebound the variable */
                v = var_find(a->sh->scope, nbuf);
                if (!v)
                        v = var_set(a->sh->scope, nbuf);
                l->v = v;
        }
        if (!v)
                return;
        if (v->attrs & V_READONLY) {
                warnx_("%s: readonly variable", v->name);
                if (!a->err)
                        a->err = 4; /* already reported */
                return;
        }
        if (sh_var_noassign(a->sh, v->name)) {
                if (!a->err)
                        a->err = 4;
                return;
        }
        char nbuf[32];
        const char* buf = a_itoa(val, nbuf);
        if (l->is_assoc) {
                var_assoc_set(v, l->key, buf);
        } else if (l->has_idx || (v->attrs & (V_ARRAY | V_ASSOC))) {
                /* a subscripted assignment always makes an array (bash) */
                intmax_t i = l->idx;
                if (i < 0) {
                        /* a scalar still has element 0 for writes (bash) */
                        intmax_t max = (v->attrs & (V_ARRAY | V_ASSOC)) ? var_array_max(v) : 0;
                        if (max == INTMAX_MAX) {
                                i = INTMAX_MAX;
                        } else if (i < -(max + 1)) {
                                i = -1;
                        } else {
                                i += max + 1;
                        }
                }
                if (i < 0)
                        return; /* the read of the element already warned */
                if (!(v->attrs & (V_ARRAY | V_ASSOC)) && !l->has_idx) {
                        /* plain assignment to a scalar */
                        a_store(v, buf);
                } else if (v->attrs & V_ASSOC) {
                        /* no subscript on an associative variable: key "0" */
                        var_assoc_set(v, l->has_idx ? buf : "0", buf);
                } else {
                        /* an explicit subscript always makes an array (bash) */
                        var_array_set(v, (size_t)i, buf);
                }
        } else {
                a_store(v, buf);
        }
        if (v->name[0] == 'L')
                sh_locale_var_changed(a->sh, v->name);
        if (!strcmp(v->name, "RANDOM") && v->value)
                sh_random_seed(a->sh, strtoll(v->value, NULL, 10));
        else if (!strcmp(v->name, "SECONDS") && v->value)
                a->sh->start_time = time(NULL) - (time_t)strtoll(v->value, NULL, 10);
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
                /* Q_ARITH escapes special chars from expansions with a backslash */
                if (has_sub) {
                        char* d = sub;
                        for (char* p = sub; *p; p++) {
                                if (*p == '\\' && p[1] && strchr("[]$`~\\'\"", p[1]))
                                        p++;
                                *d++ = *p;
                        }
                        *d = 0;
                }
                const char* nonnull name_span = a->t.name;
                size_t name_span_len = a->t.name_len;
                const char* nullable sub_span = a->t.sub;
                size_t sub_span_len = a->t.sub_len;
                a_next(a);
                /* dynamic even if an environment variable of that name
                 * exists (bash) */
                if (!has_sub && name[0] == 'L' && !strcmp(name, "LINENO")) {
                        r.val = a->sh->ps.trap_lineno > 0 ? a->sh->ps.trap_lineno
                                                          : a->sh->ps.current_line;
                        return r;
                }
                if (!has_sub && name[0] == 'R' && !strcmp(name, "RANDOM")) {
                        if (a->noeval)
                                return r;
                        var* nullable rv = var_find(a->sh->scope, name);
                        if (!rv)
                                rv = var_set(a->sh->scope, name);
                        rv->attrs |= V_INTEGER;
                        r.lval = 1;
                        r.v = rv;
                        r.name = name_span;
                        r.name_len = name_span_len;
                        r.val = sh_random_next(a->sh);
                        return r;
                }
                if (!has_sub && name[0] == 'S' && !strcmp(name, "SECONDS")) {
                        var* nullable sv = var_find(a->sh->scope, name);
                        if (!sv)
                                sv = var_set(a->sh->scope, name);
                        sv->attrs |= V_INTEGER;
                        r.lval = 1;
                        r.v = sv;
                        r.name = name_span;
                        r.name_len = name_span_len;
                        r.val = (intmax_t)(time(NULL) - a->sh->start_time);
                        return r;
                }
                var* nullable v = var_find(a->sh->scope, name);
                /* `name = expr' does not read the old value (bash) */
                int skip_old = a->t.type == AT_OP && a->t.op[0] == '=' && a->t.op[1] == '\0';
                if (has_sub) {
                        if (a->t.sub_len == 0) {
                                /* bash reports an empty subscript but keeps
                                 * the expression value and does not store */
                                r.lval = 1;
                                r.has_idx = 1;
                                r.bad_sub = 1;
                                r.name = name_span;
                                r.name_len = name_span_len;
                                r.v = v;
                                r.val = 0;
                                return r;
                        }
                        if (v && (v->attrs & V_ASSOC)) {
                                r.lval = 1;
                                r.v = v;
                                r.is_assoc = 1;
                                arena* nullable ar = sh_scratch_arena(a->sh);
                                r.key = ar ? arena_strdup(ar, sub) : xstrdup(sub);
                                r.name = name_span;
                                r.name_len = name_span_len;
                                r.val = skip_old ? 0 : elem_value(a, v, 0, 0, 1, sub, a->depth);
                                return r;
                        }
                        if (skip_old) {
                                /* bash binds array elements from right to left:
                                 * evaluate the subscript after the RHS */
                                r.lval = 1;
                                r.has_idx = 1;
                                r.defer_idx = 1;
                                r.sub = sub_span;
                                r.sub_len = sub_span_len;
                                r.name = name_span;
                                r.name_len = name_span_len;
                                r.v = v;
                                r.val = 0;
                                return r;
                        }
                        intmax_t idx = 0;
                        if (!a->noeval) {
                                int err = 0;
                                idx = eval_subscript(a, sub, &err);
                                if (err)
                                        a->err = 6;
                        }
                        /* expansion may have unset or rebound the variable */
                        v = var_find(a->sh->scope, name);
                        r.has_idx = 1;
                        r.idx = idx;
                        r.name = name_span;
                        r.name_len = name_span_len;
                        if (!v) {
                                /* do not create on plain reference; only on assignment */
                                r.lval = 1;
                                r.val = 0;
                                r.unset = !a->noeval;
                                return r;
                        }
                        r.lval = 1;
                        r.v = v;
                        r.val = skip_old ? 0 : elem_value(a, v, 1, idx, 0, NULL, a->depth);
                        return r;
                }
                if (!v) {
                        switch (name[0]) {
                        case 'R':
                                if (!strcmp(name, "RANDOM")) {
                                        r.val = sh_random_next(a->sh);
                                        return r;
                                }
                                break;
                        case 'S':
                                if (!strcmp(name, "SECONDS")) {
                                        r.val = (intmax_t)(time(NULL) - a->sh->start_time);
                                        return r;
                                }
                                break;
                        case 'U':
                                if (!strcmp(name, "UID")) {
                                        r.val = getuid();
                                        return r;
                                }
                                break;
                        case 'E':
                                if (!strcmp(name, "EUID")) {
                                        r.val = geteuid();
                                        return r;
                                }
                                break;
                        case 'P':
                                if (!strcmp(name, "PPID")) {
                                        r.val = getppid();
                                        return r;
                                }
                                break;
                        case 'B':
                                if (!strcmp(name, "BASHPID")) {
                                        r.val = getpid();
                                        return r;
                                }
                                break;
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
                r.name = name_span;
                r.name_len = name_span_len;
                r.val = skip_old ? 0 : elem_value(a, v, 0, 0, 0, NULL, a->depth);
                return r;
        }
        if (a_is_op(a, "(")) {
                a_next(a);
                intmax_t v = 0;
                if (a_enter(a)) {
                        v = a_comma(a);
                        a_leave(a);
                }
                a_expect_op(a, ")");
                r.val = v;
                return r;
        }
        a->err = 1;
        return r;
}

/* Shared checks for pre/post ++ and --.
 *
 * bash's arithmetic evaluator (expr.c: expassign) requires the operand of
 * ++/-- to be an lvalue (otherwise error 1), checks unset tracking, and
 * rejects writing through an lvalue immediately followed by an assignment
 * operator with error 3 ("inc/dec result is not an assignable lvalue").
 * Returns 1 when the assignment-operator error applies; the caller then
 * skips the write and returns its own result shape (post returns the old
 * value, pre returns the value without lval).
 *
 * Resources: updates A->err; V is the operand value owned by caller's stack. */
static int incdec_lvalue_checks(ap* nonnull a, aval* nonnull v)
{
        if (!v->lval)
                a->err = 1;
        a_check_unset(a, v);
        if (a->t.type == AT_OP && is_assign_op(a->t.op)) {
                a->err = 3; /* inc/dec result is not an assignable lvalue */
                return 1;
        }
        return 0;
}

static aval a_postfix(ap* nonnull a)
{
        aval v = a_primary(a);
        while (a_is_op(a, "++") || a_is_op(a, "--")) {
                int inc = a->t.op[0] == '+';
                a_next(a);
                if (incdec_lvalue_checks(a, &v)) {
                        v.lval = 0;
                        break;
                }
                intmax_t old = v.val;
                intmax_t nv = inc ? (intmax_t)((uintmax_t)old + 1)
                                   : (intmax_t)((uintmax_t)old - 1);
                assign_lval(a, &v, nv);
                v.val = old;
                v.lval = 0;
        }
        return v;
}

/* ---- binary operators: precedence climbing ---- */

static int binop_prec(const char* nonnull op)
{
        if (op[2])
                return 0; /* only the compound assignments <<= >>= **= are 3 chars */
        char c0 = op[0], c1 = op[1];
        if (c1 == '=' && strchr("+-*/%&^|", c0))
                return 0; /* += -= ... are assignments, not binary ops */
        if ((c0 == '+' || c0 == '-') && c1 == c0)
                return 0; /* ++ / -- are inc/dec tokens, never binary */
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

/* Parse the operand of a unary operator under the recursion guard.
 *
 * bash's arithmetic evaluator (expr.c: expcom) bounds unary nesting with a
 * depth counter; when the guard trips the operand evaluates as zero.  All
 * prefix operators (!, ~, unary +/-, prefix ++/--) share this entry.
 *
 * Resources: no allocation; returns an aval with the operand's
 * val/unset/lval (or zero when a_enter reports overflow). */
static aval a_unary_operand(ap* nonnull a)
{
        aval v = {0};
        if (a_enter(a)) {
                v = a_unary(a);
                a_leave(a);
        }
        return v;
}

static aval a_pre_incdec(ap* nonnull a, int inc)
{
        a_next(a);
        aval v = a_unary_operand(a);
        if (incdec_lvalue_checks(a, &v))
                return (aval){.val = v.val};
        intmax_t nv = inc ? (intmax_t)((uintmax_t)v.val + 1)
                           : (intmax_t)((uintmax_t)v.val - 1);
        assign_lval(a, &v, nv);
        return (aval){.val = nv};
}

static aval a_unary(ap* nonnull a)
{
        if (a->t.type == AT_OP) {
                char c1 = a->t.op[1];
                switch (a->t.op[0]) {
                case '!':
                        if (!c1) {
                                a_next(a);
                                aval v = a_unary_operand(a);
                                return (aval){.val = !v.val, .unset = v.unset};
                        }
                        break;
                case '~':
                        a_next(a);
                        {
                                aval v = a_unary_operand(a);
                                return (aval){.val = ~v.val, .unset = v.unset};
                        }
                case '+':
                        if (!c1) {
                                a_next(a);
                                return a_unary_operand(a);
                        }
                        if (c1 == '+')
                                return a_pre_incdec(a, 1);
                        break;
                case '-':
                        if (!c1) {
                                a_next(a);
                                aval v = a_unary_operand(a);
                                return (aval){.val = (intmax_t)(0 - (uintmax_t)v.val), .unset = v.unset};
                        }
                        if (c1 == '-')
                                return a_pre_incdec(a, 0);
                        break;
                }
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
                                if (a_enter(a)) {
                                        a_binary(a, prec + 1);
                                        a_leave(a);
                                }
                                a->noeval = 0;
                                l.val = c0 == '|' ? 1 : 0;
                        } else {
                                aval r = {0};
                                if (a_enter(a)) {
                                        r = a_binary(a, prec + 1);
                                        a_leave(a);
                                }
                                a_check_unset(a, &r);
                                l.val = c0 == '&' ? (l.val && r.val)
                                                  : (l.val || r.val);
                        }
                } else {
                        aval r = {0};
                        if (a_enter(a)) {
                                r = a_binary(a, prec + (right ? 0 : 1));
                                a_leave(a);
                        }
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
                aval m = {0};
                if (a_enter(a)) {
                        m = a_assign(a);
                        a_leave(a);
                }
                a_expect_op(a, ":");
                int saved = a->noeval;
                a->noeval = 1;
                if (a_enter(a)) {
                        a_ternary(a);
                        a_leave(a);
                }
                a->noeval = saved;
                m.lval = 0; /* the result of ?: is not an lvalue */
                return m;
        }
        int saved = a->noeval;
        a->noeval = 1;
        if (a_enter(a)) {
                a_assign(a);
                a_leave(a);
        }
        a->noeval = saved;
        a_expect_op(a, ":");
        aval e = {0};
        if (a_enter(a)) {
                e = a_ternary(a);
                a_leave(a);
        }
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

/* Integer division / modulo with bash's guards.
 *
 * bash arithmetic (expr.c: expassign) sets error 2 on division by zero and
 * yields 0; INTMAX_MIN / -1 wraps to INTMAX_MIN (avoiding SIGFPE) and
 * INTMAX_MIN % -1 is 0.  MOD selects % instead of /.  Shared by `/= ' and
 * `%='.
 *
 * Resources: pure integer math; updates a->err; no allocation. */
static intmax_t arith_divmod(ap* nonnull a, intmax_t l, intmax_t r, int mod)
{
        if (r == 0) {
                if (!a->err && !a->noeval)
                        a->err = 2; /* division by 0 */
                return 0;
        }
        if (l == INTMAX_MIN && r == -1)
                return mod ? 0 : INTMAX_MIN;
        return mod ? l % r : l / r;
}

static aval a_assign(ap* nonnull a)
{
        aval l = a_ternary(a);
        if (a->t.type == AT_OP && is_assign_op(a->t.op)) {
                char op[4];
                snprintf(op, sizeof(op), "%s", a->t.op);
                a_next(a);
                aval r = {0};
                if (a_enter(a)) {
                        r = a_assign(a);
                        a_leave(a);
                }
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
                        nv = arith_divmod(a, l.val, r.val, 0);
                } else if (!strcmp(op, "%=")) {
                        nv = arith_divmod(a, l.val, r.val, 1);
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

static intmax_t arith_depth(shell* nonnull sh, const char* nonnull expr, int depth, int* nullable err, int expanded)
{
        ap a = {.sh = sh, .p = expr, .depth = depth, .expanded = expanded};
        a_next(&a);
        if (a.t.type == AT_END) {
                /* empty expression is 0, but an invalid leading character
                 * is a syntax error */
                if (err)
                        *err = a.err;
                return 0;
        }
        intmax_t v = a_comma(&a);
        if (a.t.type != AT_END && a.err != 5 && a.err != 7)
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
        intmax_t v = arith_depth(sh, expr, 0, &e, 0);
        if (err)
                *err = e;
        return v;
}

intmax_t arith_eval_expanded(shell* nonnull sh, const char* nonnull expr, int* nullable err)
{
        int e = 0;
        intmax_t v = arith_depth(sh, expr, 0, &e, 1);
        if (err)
                *err = e;
        return v;
}
