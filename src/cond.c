// vim: set sw=8 ts=8 et:
#include "cond.h"

#include "arith.h"
#include "builtins.h"
#include "expand.h"
#include "pattern.h"

typedef struct cctx {
        shell* sh;
        const char* p;
        const char* end;

        int type;
        const char* ts;
        const char* te;

        int nl; /* a newline was skipped before the current token */
        int regex_next;
        int pattern_next;
        int extglob;      /* parse-time shopt extglob */
        int cond_mode;    /* a bare ]] token ends the expression */
        int error;        /* regex error: [[ ]] returns 2 */
        int syntax_error; /* malformed [[ ]] expression: fatal */
} cctx;

enum { CT_END,
       CT_WORD,
       CT_AND,
       CT_OR,
       CT_LPAREN,
       CT_RPAREN,
       CT_LT,
       CT_GT,
       CT_BANG };

static void c_next(cctx* c)
{
        int nl = 0;
        while (c->p < c->end && (*c->p == ' ' || *c->p == '\t' || *c->p == '\n')) {
                if (*c->p == '\n')
                        nl = 1;
                c->p++;
        }
        c->nl = nl;
        if (c->p >= c->end) {
                c->type = CT_END;
                c->ts = c->te = c->end;
                return;
        }
        char ch = *c->p;
        c->ts = c->p;
        /* inside =~ or == RHS the whole token is a regex/pattern word */
        int regex = c->regex_next || c->pattern_next;
        c->regex_next = 0;
        c->pattern_next = 0;
        if (!regex && ch == '(') {
                c->p++;
                c->te = c->p;
                c->type = CT_LPAREN;
                return;
        }
        if (!regex && ch == ')') {
                c->p++;
                c->te = c->p;
                c->type = CT_RPAREN;
                return;
        }
        if (!regex && ch == '<' && !(c->p + 1 < c->end && c->p[1] == '(')) {
                c->p++;
                c->te = c->p;
                c->type = CT_LT;
                return;
        }
        if (!regex && ch == '>' && !(c->p + 1 < c->end && c->p[1] == '(')) {
                c->p++;
                c->te = c->p;
                c->type = CT_GT;
                return;
        }
        if (ch == '&' && c->p + 1 < c->end && c->p[1] == '&') {
                c->p += 2;
                c->te = c->p;
                c->type = CT_AND;
                return;
        }
        if (ch == '|' && c->p + 1 < c->end && c->p[1] == '|') {
                c->p += 2;
                c->te = c->p;
                c->type = CT_OR;
                return;
        }
        if (ch == '!' && (c->p + 1 >= c->end || c->p[1] == ' ' || c->p[1] == '\t' ||
                          c->p[1] == '\n' || c->p[1] == ')' ||
                          (c->p[1] == '(' && !c->extglob))) {
                c->p++;
                c->te = c->p;
                c->type = CT_BANG;
                return;
        }

        /* word */
        int pdepth = 0;
        while (c->p < c->end) {
                char x = *c->p;
                if (x == '\\' && c->p + 1 < c->end) {
                        c->p += 2;
                        continue;
                }
                if (x == '\'') {
                        const char* q = scan_skip_sq(c->p, c->end);
                        c->p = q;
                        continue;
                }
                if (x == '"') {
                        const char* q = scan_skip_dq(c->p, c->end);
                        c->p = q;
                        continue;
                }
                if (x == '`') {
                        const char* q = scan_skip_bt(c->p, c->end);
                        c->p = q;
                        continue;
                }
                if (x == '$') {
                        const char* q = scan_skip_dollar(c->p, c->end);
                        c->p = q;
                        continue;
                }
                if ((x == '<' || x == '>') && c->p + 1 < c->end && c->p[1] == '(') {
                        c->p = scan_skip_group(c->p + 2, c->end, '(', ')');
                        continue;
                }
                if (x == ' ' || x == '\t' || x == '\n') {
                        /* spaces inside a regexp group belong to the regexp */
                        if (regex && pdepth > 0) {
                                c->p++;
                                continue;
                        }
                        break;
                }
                if (!regex && x == '(' && c->p > c->ts && strchr("@+!*?", c->p[-1]) &&
                    c->extglob) {
                        /* extglob group is part of the word */
                        c->p = scan_skip_group(c->p + 1, c->end, '(', ')');
                        continue;
                }
                if (!regex && (x == '(' || x == ')' || x == '<' || x == '>'))
                        break;
                if (!regex && (x == '&' || x == '|' || x == ';'))
                        break;
                if (regex && x == '(')
                        pdepth++;
                else if (regex && x == ')' && pdepth > 0)
                        pdepth--;
                c->p++;
        }
        c->te = c->p;
        c->type = CT_WORD;
        size_t wl = (size_t)(c->te - c->ts);
        if (regex && pdepth > 0)
                c->syntax_error = 1; /* unclosed ( ) in a regexp */
        if (c->cond_mode && wl == 2 && c->ts[0] == ']' && c->ts[1] == ']') {
                c->type = CT_END;
                return;
        }
        if (wl == 2 && !strncmp(c->ts, "=~", 2))
                c->regex_next = 1;
        else if ((wl == 2 && (!strncmp(c->ts, "==", 2) || !strncmp(c->ts, "!=", 2))) ||
                 (wl == 1 && c->ts[0] == '='))
                c->pattern_next = 1;
}

static char* tok_str(const cctx* c)
{
        return xstrndup(c->ts, (size_t)(c->te - c->ts));
}

static char* expand_operand(shell* sh, const char* s, const char* e)
{
        char* raw = xstrndup(s, (size_t)(e - s));
        strvec v;
        sv_init(&v);
        expand_word(sh, raw, XF_TILDE, &v);
        /* several fields (e.g. $@ or an array) are joined with spaces */
        strbuf b;
        sb_init(&b);
        for (size_t i = 0; i < v.len; i++) {
                if (i)
                        sb_putc(&b, ' ');
                sb_puts(&b, v.v[i]);
        }
        sv_free(&v);
        free(raw);
        return sb_finish(&b);
}

/* [[ ]] expands a leading unquoted ~ on the right-hand pattern (bash) */
static char* expand_rhs_tilde(shell* sh, const char* raw)
{
        if (raw[0] != '~')
                return xstrdup(raw);
        const char* home = var_get_str(sh->scope, "HOME");
        if (!home || (raw[1] && raw[1] != '/'))
                return xstrdup(raw);
        strbuf b;
        sb_init(&b);
        sb_puts(&b, home);
        sb_puts(&b, raw + 1);
        return sb_finish(&b);
}

static int file_test(const char* op, const char* arg)
{
        struct stat st;
        int ok = 0;
        char o = op[1];
        switch (o) {
        case 'a':
        case 'e':
                return stat(arg, &st) == 0;
        case 'b':
                return stat(arg, &st) == 0 && S_ISBLK(st.st_mode);
        case 'c':
                return stat(arg, &st) == 0 && S_ISCHR(st.st_mode);
        case 'd':
                return stat(arg, &st) == 0 && S_ISDIR(st.st_mode);
        case 'f':
                return stat(arg, &st) == 0 && S_ISREG(st.st_mode);
        case 'g':
                return stat(arg, &st) == 0 && (st.st_mode & S_ISGID);
        case 'h':
        case 'L':
                return lstat(arg, &st) == 0 && S_ISLNK(st.st_mode);
        case 'k':
                return stat(arg, &st) == 0 && (st.st_mode & S_ISVTX);
        case 'p':
                return stat(arg, &st) == 0 && S_ISFIFO(st.st_mode);
        case 'r':
                return access(arg, R_OK) == 0;
        case 's':
                return stat(arg, &st) == 0 && st.st_size > 0;
        case 'u':
                return stat(arg, &st) == 0 && (st.st_mode & S_ISUID);
        case 'w':
                return access(arg, W_OK) == 0;
        case 'x':
                return access(arg, X_OK) == 0;
        case 'G':
                return stat(arg, &st) == 0 && st.st_gid == getegid();
        case 'N':
                return stat(arg, &st) == 0 && (st.st_mtime > st.st_atime);
        case 'O':
                return stat(arg, &st) == 0 && st.st_uid == geteuid();
        case 'S':
                return stat(arg, &st) == 0 && S_ISSOCK(st.st_mode);
        case 'n':
                return arg[0] != 0;
        case 'z':
                return arg[0] == 0;
        case 't': {
                long fd = strtol(arg, NULL, 10);
                return isatty((int)fd) == 1;
        }
        case 'R': {
                var* v = var_find(0, arg);
                (void)v;
                return 0;
        }
        default:
                (void)ok;
                return 0;
        }
}

static int option_test(shell* sh, const char* name)
{
        return shell_option_on(sh, name);
}

/* -v/-o/-R, shared with test(1); returns -1 for other operators */
int shell_unary_special(shell* sh, const char* op, const char* arg, int* error)
{
        if (!strcmp(op, "-v")) {
                const char* br = strchr(arg, '[');
                if (br) {
                        char* name = xstrndup(arg, (size_t)(br - arg));
                        var* v = var_find(sh->scope, name);
                        free(name);
                        if (!v)
                                return 0;
                        const char* rb = strrchr(br, ']');
                        char* sub = rb ? xstrndup(br + 1, (size_t)(rb - br - 1)) : xstrdup("");
                        int res;
                        if (v->attrs & V_ASSOC) {
                                char* key = expand_to_string(sh, sub);
                                res = var_assoc_get(v, key) != NULL;
                                free(key);
                        } else if (!(v->attrs & V_ARRAY)) {
                                /* a scalar counts as [0] */
                                if (!strcmp(sub, "@") || !strcmp(sub, "*")) {
                                        res = v->value != NULL;
                                } else {
                                        int err = 0;
                                        intmax_t idx = arith_eval(sh, sub, &err);
                                        res = !err && idx == 0 && v->value != NULL;
                                }
                        } else if (!strcmp(sub, "@") || !strcmp(sub, "*")) {
                                res = var_array_count(v) > 0;
                        } else {
                                int err = 0;
                                intmax_t idx = arith_eval(sh, sub, &err);
                                res = !err && var_array_get(v, idx) != NULL;
                        }
                        free(sub);
                        return res;
                }
                return var_is_set(sh->scope, arg);
        }
        if (!strcmp(op, "-o"))
                return option_test(sh, arg);
        if (!strcmp(op, "-R")) {
                var* v = var_find_raw(sh->scope, arg);
                return v && (v->attrs & V_NAMEREF);
        }
        return -1;
}

static int unary_test(shell* sh, const char* op, const char* arg, int* error)
{
        int sp = shell_unary_special(sh, op, arg, error);
        if (sp >= 0)
                return sp;
        if (!strcmp(op, "-t")) {
                char* end = NULL;
                long fd = strtol(arg, &end, 10);
                if (!*arg || (end && *end)) {
                        warnx_("[[: %s: integer expected", arg);
                        *error = 1;
                        return 0;
                }
                return isatty((int)fd) == 1;
        }
        return file_test(op, arg);
}

static int arith_cmp(shell* sh, const char* a, const char* op, const char* b, int* ok)
{
        int err = 0;
        intmax_t x = arith_eval(sh, a, &err);
        int err2 = 0;
        intmax_t y = arith_eval(sh, b, &err2);
        *ok = !err && !err2;
        if (!strcmp(op, "-eq"))
                return x == y;
        if (!strcmp(op, "-ne"))
                return x != y;
        if (!strcmp(op, "-lt"))
                return x < y;
        if (!strcmp(op, "-le"))
                return x <= y;
        if (!strcmp(op, "-gt"))
                return x > y;
        return x >= y;
}

static int mtim_cmp(const struct stat* a, const struct stat* b)
{
        if (a->st_mtim.tv_sec != b->st_mtim.tv_sec)
                return a->st_mtim.tv_sec > b->st_mtim.tv_sec ? 1 : -1;
        if (a->st_mtim.tv_nsec != b->st_mtim.tv_nsec)
                return a->st_mtim.tv_nsec > b->st_mtim.tv_nsec ? 1 : -1;
        return 0;
}

static int file_cmp(const char* a, const char* op, const char* b)
{
        struct stat sa, sb;
        int ha = stat(a, &sa) == 0;
        int hb = stat(b, &sb) == 0;
        if (!strcmp(op, "-nt")) {
                if (!ha)
                        return 0;
                if (!hb)
                        return 1;
                return mtim_cmp(&sa, &sb) > 0;
        }
        if (!strcmp(op, "-ot")) {
                if (!hb)
                        return 0;
                if (!ha)
                        return 1;
                return mtim_cmp(&sa, &sb) < 0;
        }
        /* -ef */
        return ha && hb && sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
}

static char* regex_from_pattern(const char* s, const unsigned char* q)
{
        strbuf b;
        sb_init(&b);
        for (size_t i = 0; s[i]; i++) {
                char c = s[i];
                if (q && q[i]) {
                        if (strchr("\\^$.[]|()*+?{}-", c))
                                sb_putc(&b, '\\');
                        sb_putc(&b, c);
                } else {
                        sb_putc(&b, c);
                }
        }
        return sb_finish(&b);
}

static void set_rematch(shell* sh, const char* subject, regmatch_t* m, size_t nm)
{
        var* v = var_set(sh->scope, "BASH_REMATCH");
        v->attrs |= V_ARRAY;
        var_array_clear(v);
        size_t count = 0;
        for (size_t i = 0; i < nm; i++)
                if (m[i].rm_so >= 0)
                        count = i + 1;
        for (size_t i = 0; i < count; i++) {
                if (m[i].rm_so < 0) {
                        var_array_set(v, i, "");
                        continue;
                }
                char* s = xstrndup(subject + m[i].rm_so, (size_t)(m[i].rm_eo - m[i].rm_so));
                var_array_set(v, i, s);
                free(s);
        }
}

static void clear_rematch(shell* sh)
{
        var* v = var_find(sh->scope, "BASH_REMATCH");
        if (!v)
                return;
        var_array_clear(v);
}

static int regex_test(shell* sh, const char* subject, const char* pat, const unsigned char* q,
                      int* error)
{
        char* re = regex_from_pattern(pat, q);
        regex_t rx;
        int flags = REG_EXTENDED | (sh->shopt_nocasematch ? REG_ICASE : 0);
        int r = regcomp(&rx, re, flags);
        if (r != 0) {
                warnx_("[[: invalid regular expression `%s'", re);
                *error = 1;
                free(re);
                return 0;
        }
        free(re);
        size_t nm = rx.re_nsub + 1;
        regmatch_t* m = xmalloc(nm * sizeof(*m));
        int ok = regexec(&rx, subject, nm, m, 0) == 0;
        if (ok)
                set_rematch(sh, subject, m, nm);
        else
                clear_rematch(sh);
        free(m);
        regfree(&rx);
        return ok;
}

static int c_or(cctx* c);
static int c_and(cctx* c);
static int c_not(cctx* c);

static int is_unary_op(const char* s, size_t n)
{
        if (n != 2 || s[0] != '-')
                return 0;
        return strchr("abcdefghkprstuwxGLNOSnzovR", s[1]) != NULL;
}

static int is_binary_op(const char* s, size_t n)
{
        static const char* const ops[] = {"==", "=", "!=", "<", ">", "=~", "-eq", "-ne",
                                          "-lt", "-le", "-gt", "-ge", "-nt", "-ot", "-ef", NULL};
        for (int i = 0; ops[i]; i++)
                if (strlen(ops[i]) == n && !strncmp(ops[i], s, n))
                        return 1;
        return 0;
}

static int c_primary(cctx* c)
{
        shell* sh = c->sh;
        if (c->type == CT_LPAREN) {
                c_next(c);
                int v = c_or(c);
                if (c->type != CT_RPAREN)
                        return 0;
                c_next(c);
                return v;
        }
        if (c->type == CT_WORD) {
                const char *a_s = c->ts, *a_e = c->te;
                char* a_raw = tok_str(c);
                c_next(c);
                if (c->type == CT_WORD && is_binary_op(c->ts, (size_t)(c->te - c->ts))) {
                        if (c->nl) {
                                /* a newline cannot precede a binary operator */
                                c->syntax_error = 1;
                                free(a_raw);
                                return 0;
                        }
                        char* op = tok_str(c);
                        c_next(c);
                        if (c->type != CT_WORD || c->nl) {
                                c->syntax_error = 1;
                                free(a_raw);
                                free(op);
                                return 0;
                        }
                        const char *b_s = c->ts, *b_e = c->te;
                        c_next(c);
                        char* a = expand_operand(sh, a_s, a_e);
                        int r = 0;
                        if (!strcmp(op, "==") || !strcmp(op, "=") || !strcmp(op, "!=")) {
                                unsigned char* q = NULL;
                                char* raw0 = xstrndup(b_s, (size_t)(b_e - b_s));
                                char* raw = expand_rhs_tilde(sh, raw0);
                                free(raw0);
                                char* pat = expand_pattern(sh, raw, &q);
                                free(raw);
                                char* pat_l = NULL;
                                char* a_l = NULL;
                                const char* pu = pat;
                                const char* su = a;
                                if (sh->shopt_nocasematch) {
                                        pat_l = str_tolower_dup(pat);
                                        a_l = str_tolower_dup(a);
                                        pu = pat_l;
                                        su = a_l;
                                }
                                int m = sh_match_extglob(pu, q, su); /* [[ == ]] always uses extglob */
                                free(pat_l);
                                free(a_l);
                                free(pat);
                                free(q);
                                r = !strcmp(op, "!=") ? !m : m;
                        } else if (!strcmp(op, "=~")) {
                                unsigned char* q = NULL;
                                char* raw0 = xstrndup(b_s, (size_t)(b_e - b_s));
                                char* raw = expand_rhs_tilde(sh, raw0);
                                free(raw0);
                                char* pat = expand_pattern(sh, raw, &q);
                                free(raw);
                                r = regex_test(sh, a, pat, q, &c->error);
                                free(pat);
                                free(q);
                        } else if (!strcmp(op, "-nt") || !strcmp(op, "-ot") || !strcmp(op, "-ef")) {
                                char* b = expand_operand(sh, b_s, b_e);
                                r = file_cmp(a, op, b);
                                free(b);
                        } else {
                                char* b = expand_operand(sh, b_s, b_e);
                                int ok = 1;
                                r = arith_cmp(sh, a, op, b, &ok);
                                if (!ok)
                                        r = 0;
                                free(b);
                        }
                        free(a);
                        free(a_raw);
                        free(op);
                        return r;
                }
                if (c->type == CT_LT || c->type == CT_GT) {
                        int is_lt = c->type == CT_LT;
                        c_next(c);
                        if (c->type != CT_WORD) {
                                free(a_raw);
                                return 0;
                        }
                        char* a = expand_operand(sh, a_s, a_e);
                        char* b = expand_operand(sh, c->ts, c->te);
                        c_next(c);
                        int r = is_lt ? strcmp(a, b) < 0 : strcmp(a, b) > 0;
                        free(a);
                        free(b);
                        free(a_raw);
                        return r;
                }
                if (is_unary_op(a_s, (size_t)(a_e - a_s))) {
                        if (c->type != CT_WORD) {
                                c->syntax_error = 1;
                                free(a_raw);
                                return 0;
                        }
                        char* arg = expand_operand(sh, c->ts, c->te);
                        c_next(c);
                        int r = unary_test(sh, a_raw, arg, &c->error);
                        free(a_raw);
                        free(arg);
                        return r;
                }
                char* a = expand_operand(sh, a_s, a_e);
                int r = a[0] != 0;
                free(a);
                free(a_raw);
                return r;
        }
        /* an operator where an operand is expected */
        c->syntax_error = 1;
        return 0;
}

static int c_not(cctx* c)
{
        if (c->type == CT_BANG) {
                c_next(c);
                if (c->type == CT_END || c->type == CT_RPAREN) {
                        c->syntax_error = 1;
                        return 0;
                }
                return !c_not(c);
        }
        return c_primary(c);
}

static int c_and(cctx* c)
{
        int v = c_not(c);
        while (c->type == CT_AND) {
                c_next(c);
                int r = c_not(c);
                v = v && r;
        }
        return v;
}

static int c_or(cctx* c)
{
        int v = c_and(c);
        while (c->type == CT_OR) {
                c_next(c);
                int r = c_and(c);
                v = v || r;
        }
        return v;
}

/* ---------------- parse: text -> IR ---------------- */

typedef struct nodevec {
        cond_node** v;
        size_t n;
        size_t cap;
} nodevec;

static void nv_push(nodevec* nv, cond_node* n)
{
        if (nv->n == nv->cap) {
                nv->cap = nv->cap ? nv->cap * 2 : 4;
                nv->v = xrealloc(nv->v, nv->cap * sizeof(*nv->v));
        }
        nv->v[nv->n++] = n;
}

static cond_node* cn_new(arena* a, cond_type t)
{
        cond_node* n = arena_alloc(a, sizeof(*n));
        memset(n, 0, sizeof(*n));
        n->type = t;
        return n;
}

static char* span_dup(arena* a, const char* s, const char* e)
{
        return arena_strndup(a, s, (size_t)(e - s));
}

static cond_node* cp_error(cctx* c)
{
        c->syntax_error = 1;
        return NULL;
}

static cond_node* cn_chain(arena* a, cond_type t, nodevec* nv)
{
        if (nv->n == 1) {
                cond_node* r = nv->v[0];
                free(nv->v);
                nv->v = NULL;
                nv->n = 0;
                return r;
        }
        cond_node* n = cn_new(a, t);
        n->u.chain.v = arena_alloc(a, nv->n * sizeof(*nv->v));
        memcpy(n->u.chain.v, nv->v, nv->n * sizeof(*nv->v));
        n->u.chain.n = nv->n;
        free(nv->v);
        nv->v = NULL;
        nv->n = 0;
        return n;
}

static cond_node* cp_or(cctx* c, arena* a);
static cond_node* cp_and(cctx* c, arena* a);
static cond_node* cp_not(cctx* c, arena* a);

static cond_node* cp_primary(cctx* c, arena* a)
{
        if (c->type == CT_LPAREN) {
                c_next(c);
                cond_node* v = cp_or(c, a);
                if (c->syntax_error)
                        return NULL;
                if (c->type != CT_RPAREN)
                        return cp_error(c);
                c_next(c);
                return v;
        }
        if (c->type != CT_WORD)
                return cp_error(c);
        const char *a_s = c->ts, *a_e = c->te;
        c_next(c);
        if (c->type == CT_WORD && is_binary_op(c->ts, (size_t)(c->te - c->ts))) {
                if (c->nl)
                        return cp_error(c);
                const char *o_s = c->ts, *o_e = c->te;
                c_next(c);
                if (c->type != CT_WORD || c->nl)
                        return cp_error(c);
                const char *b_s = c->ts, *b_e = c->te;
                c_next(c);
                cond_node* n = cn_new(a, COND_BINARY);
                n->u.binary.lhs = span_dup(a, a_s, a_e);
                n->u.binary.op = span_dup(a, o_s, o_e);
                n->u.binary.rhs = span_dup(a, b_s, b_e);
                return n;
        }
        if (c->type == CT_LT || c->type == CT_GT) {
                int is_lt = c->type == CT_LT;
                c_next(c);
                if (c->type != CT_WORD)
                        return cp_error(c);
                const char *b_s = c->ts, *b_e = c->te;
                c_next(c);
                cond_node* n = cn_new(a, COND_BINARY);
                n->u.binary.lhs = span_dup(a, a_s, a_e);
                n->u.binary.op = arena_strdup(a, is_lt ? "<" : ">");
                n->u.binary.rhs = span_dup(a, b_s, b_e);
                return n;
        }
        if (is_unary_op(a_s, (size_t)(a_e - a_s))) {
                if (c->type != CT_WORD)
                        return cp_error(c);
                const char *g_s = c->ts, *g_e = c->te;
                c_next(c);
                cond_node* n = cn_new(a, COND_UNARY);
                n->u.unary.op = span_dup(a, a_s, a_e);
                n->u.unary.arg = span_dup(a, g_s, g_e);
                return n;
        }
        cond_node* n = cn_new(a, COND_WORD);
        n->u.word.text = span_dup(a, a_s, a_e);
        return n;
}

static cond_node* cp_not(cctx* c, arena* a)
{
        if (c->type == CT_BANG) {
                c_next(c);
                if (c->type == CT_END || c->type == CT_RPAREN)
                        return cp_error(c);
                cond_node* k = cp_not(c, a);
                if (!k)
                        return NULL;
                cond_node* n = cn_new(a, COND_NOT);
                n->u.not_.kid = k;
                return n;
        }
        return cp_primary(c, a);
}

static cond_node* cp_and(cctx* c, arena* a)
{
        cond_node* first = cp_not(c, a);
        if (c->syntax_error)
                return NULL;
        if (c->type != CT_AND)
                return first;
        nodevec nv = {0};
        nv_push(&nv, first);
        while (c->type == CT_AND) {
                c_next(c);
                cond_node* r = cp_not(c, a);
                if (c->syntax_error) {
                        free(nv.v);
                        return NULL;
                }
                nv_push(&nv, r);
        }
        return cn_chain(a, COND_AND, &nv);
}

static cond_node* cp_or(cctx* c, arena* a)
{
        cond_node* first = cp_and(c, a);
        if (c->syntax_error)
                return NULL;
        if (c->type != CT_OR)
                return first;
        nodevec nv = {0};
        nv_push(&nv, first);
        while (c->type == CT_OR) {
                c_next(c);
                cond_node* r = cp_and(c, a);
                if (c->syntax_error) {
                        free(nv.v);
                        return NULL;
                }
                nv_push(&nv, r);
        }
        return cn_chain(a, COND_OR, &nv);
}

cond_node* cond_parse(arena* a, const char* start, const char* end, int extglob,
                      const char** next, const char** err)
{
        cctx c;
        memset(&c, 0, sizeof(c));
        c.extglob = extglob;
        c.cond_mode = 1;
        c.p = start;
        c.end = end;
        c_next(&c);
        if (c.type == CT_END) {
                *err = c.ts;
                return NULL;
        }
        cond_node* n = cp_or(&c, a);
        if (!n || c.syntax_error || c.type != CT_END) {
                *err = c.ts ? c.ts : c.p;
                return NULL;
        }
        *next = c.p; /* just past the closing ]] */
        return n;
}

/* ---------------- evaluate IR ---------------- */

typedef struct ectx {
        shell* sh;
        int error;
} ectx;

static int cn_eval(cond_node* n, ectx* e)
{
        shell* sh = e->sh;
        switch (n->type) {
        case COND_AND:
                for (size_t i = 0; i < n->u.chain.n; i++)
                        if (!cn_eval(n->u.chain.v[i], e))
                                return 0;
                return 1;
        case COND_OR:
                for (size_t i = 0; i < n->u.chain.n; i++)
                        if (cn_eval(n->u.chain.v[i], e))
                                return 1;
                return 0;
        case COND_NOT:
                return !cn_eval(n->u.not_.kid, e);
        case COND_WORD: {
                const char* s = n->u.word.text;
                char* v = expand_operand(sh, s, s + strlen(s));
                int r = v[0] != 0;
                free(v);
                return r;
        }
        case COND_UNARY: {
                const char* op = n->u.unary.op;
                const char* s = n->u.unary.arg;
                char* arg = expand_operand(sh, s, s + strlen(s));
                int r = unary_test(sh, op, arg, &e->error);
                free(arg);
                return r;
        }
        case COND_BINARY: {
                const char* lhs = n->u.binary.lhs;
                const char* op = n->u.binary.op;
                const char* rhs = n->u.binary.rhs;
                char* a = expand_operand(sh, lhs, lhs + strlen(lhs));
                int r = 0;
                if (!strcmp(op, "==") || !strcmp(op, "=") || !strcmp(op, "!=")) {
                        unsigned char* q = NULL;
                        char* raw0 = expand_rhs_tilde(sh, rhs);
                        char* pat = expand_pattern(sh, raw0, &q);
                        free(raw0);
                        char* pat_l = NULL;
                        char* a_l = NULL;
                        const char* pu = pat;
                        const char* su = a;
                        if (sh->shopt_nocasematch) {
                                pat_l = str_tolower_dup(pat);
                                a_l = str_tolower_dup(a);
                                pu = pat_l;
                                su = a_l;
                        }
                        int m = sh_match_extglob(pu, q, su); /* [[ == ]] always uses extglob */
                        free(pat_l);
                        free(a_l);
                        free(pat);
                        free(q);
                        r = !strcmp(op, "!=") ? !m : m;
                } else if (!strcmp(op, "=~")) {
                        unsigned char* q = NULL;
                        char* raw0 = expand_rhs_tilde(sh, rhs);
                        char* pat = expand_pattern(sh, raw0, &q);
                        free(raw0);
                        r = regex_test(sh, a, pat, q, &e->error);
                        free(pat);
                        free(q);
                } else if (!strcmp(op, "<") || !strcmp(op, ">")) {
                        char* b = expand_operand(sh, rhs, rhs + strlen(rhs));
                        r = !strcmp(op, "<") ? strcmp(a, b) < 0 : strcmp(a, b) > 0;
                        free(b);
                } else if (!strcmp(op, "-nt") || !strcmp(op, "-ot") || !strcmp(op, "-ef")) {
                        char* b = expand_operand(sh, rhs, rhs + strlen(rhs));
                        r = file_cmp(a, op, b);
                        free(b);
                } else {
                        char* b = expand_operand(sh, rhs, rhs + strlen(rhs));
                        int ok = 1;
                        r = arith_cmp(sh, a, op, b, &ok);
                        if (!ok)
                                r = 0;
                        free(b);
                }
                free(a);
                return r;
        }
        }
        return 0;
}

int cond_eval_node(shell* sh, cond_node* n)
{
        ectx e = {sh, 0};
        int v = cn_eval(n, &e);
        return e.error ? 2 : v;
}

int cond_eval(shell* sh, const char* text)
{
        cctx c;
        memset(&c, 0, sizeof(c));
        c.sh = sh;
        c.extglob = sh->shopt_extglob;
        c.p = text;
        c.end = text + strlen(text);
        c_next(&c);
        if (c.type == CT_END)
                return 0;
        int v = c_or(&c);
        if (c.type != CT_END)
                c.syntax_error = 1;
        if (c.syntax_error)
                return -2;
        return c.error ? 2 : v;
}
