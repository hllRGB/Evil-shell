// vim: set sw=8 ts=8 et:
#include "expand.h"

#include "arith.h"
#include "brace.h"
#include "builtins.h"
#include "exec.h"
#include "param.h"
#include "parser.h"
#include "pattern.h"

/* ================= xfields ================= */

typedef struct xfield {
        char* buf; /* s and q share one allocation: s = buf, q = buf + cap */
        char* s;
        unsigned char* q;
        size_t len;
        size_t cap;
        int has_quoted;
} xfield;

typedef struct xfields {
        xfield* v;
        size_t len;
        size_t cap;
} xfields;

static void xf_field_init(xfield* f)
{
        memset(f, 0, sizeof(*f));
}

static void xfs_init(xfields* x)
{
        memset(x, 0, sizeof(*x));
}

static void xf_new_field(xfields* x)
{
        if (x->len == x->cap) {
                x->cap = x->cap ? x->cap * 2 : 4;
                x->v = xrealloc(x->v, x->cap * sizeof(*x->v));
        }
        xf_field_init(&x->v[x->len++]);
}

static void xf_grow(xfield* f, size_t need)
{
        if (f->len + need + 1 <= f->cap)
                return;
        size_t old_cap = f->cap;
        size_t nc = f->cap ? f->cap : 32;
        while (nc < f->len + need + 1)
                nc *= 2;
        f->buf = xrealloc(f->buf, nc * 2);
        f->s = f->buf;
        f->q = (unsigned char*)f->buf + nc;
        if (old_cap && f->len)
                memmove(f->q, f->buf + old_cap, f->len);
        f->cap = nc;
}

static void xf_putc(xfields* x, int c, int quoted)
{
        if (x->len == 0)
                xf_new_field(x);
        xfield* f = &x->v[x->len - 1];
        xf_grow(f, 1);
        f->s[f->len] = (char)c;
        f->q[f->len] = (unsigned char)quoted;
        f->len++;
        f->s[f->len] = '\0'; /* keep it NUL-terminated */
        if (quoted == 1)
                f->has_quoted = 1;
}

static void xf_puts(xfields* x, const char* s, int quoted)
{
        if (!s || !*s)
                return;
        if (x->len == 0)
                xf_new_field(x);
        xfield* f = &x->v[x->len - 1];
        size_t n = strlen(s);
        xf_grow(f, n);
        memcpy(f->s + f->len, s, n);
        memset(f->q + f->len, quoted ? 1 : 0, n);
        f->len += n;
        f->s[f->len] = '\0';
        if (quoted)
                f->has_quoted = 1;
}

/* append n bytes with their quote mask in one go */
static void xf_putn(xfields* x, const char* s, const unsigned char* q, size_t n)
{
        if (n == 0)
                return;
        if (x->len == 0)
                xf_new_field(x);
        xfield* f = &x->v[x->len - 1];
        xf_grow(f, n);
        memcpy(f->s + f->len, s, n);
        memcpy(f->q + f->len, q, n);
        f->len += n;
        f->s[f->len] = '\0';
        for (size_t i = 0; i < n; i++)
                if (q[i] == 1) {
                        f->has_quoted = 1;
                        break;
                }
}

static void xf_mark_quoted(xfields* x)
{
        if (x->len == 0)
                xf_new_field(x);
        x->v[x->len - 1].has_quoted = 1;
}

static void xf_break(xfields* x)
{
        xf_new_field(x);
}

static void xf_free(xfields* x)
{
        for (size_t i = 0; i < x->len; i++)
                free(x->v[i].buf);
        free(x->v);
        xfs_init(x);
}

/* ================= small helpers ================= */

static char* itoa_s(intmax_t v)
{
        char buf[32];
        snprintf(buf, sizeof(buf), "%jd", v);
        return xstrdup(buf);
}

static const char* shell_ifs(shell* sh)
{
        const char* v = var_get_str(sh->scope, "IFS");
        return v ? v : " \t\n";
}

static char* join_vals(char** v, size_t n, const char* sep)
{
        strbuf b;
        sb_init(&b);
        for (size_t i = 0; i < n; i++) {
                if (i)
                        sb_puts(&b, sep);
                sb_puts(&b, v[i]);
        }
        return sb_finish(&b);
}

static char* join_vals_all(xfields* x)
{
        strbuf b;
        sb_init(&b);
        for (size_t i = 0; i < x->len; i++) {
                if (i)
                        sb_putc(&b, ' ');
                for (size_t j = 0; j < x->v[i].len; j++)
                        sb_putc(&b, x->v[i].s[j]);
        }
        return sb_finish(&b);
}

static int pattern_match(shell* sh, const char* pat, const unsigned char* q, const char* str)
{
        if (sh->shopt_extglob)
                return sh_match_extglob(pat, q, str);
        return sh_match(pat, q, str);
}

/* ================= brace expansion ================= */

static int parse_int_exact(const char* s, size_t n, long long* out)
{
        if (n == 0)
                return 0;
        char* tmp = xstrndup(s, n);
        char* end = NULL;
        errno = 0;
        long long v = strtoll(tmp, &end, 10);
        int ok = end && *end == '\0' && errno == 0;
        free(tmp);
        if (ok)
                *out = v;
        return ok;
}

static int brace_ws(char c)
{
        return c == ' ' || c == '\t' || c == '\n';
}

/* replicate bash's brace_gobbler state machine.
 * Returns the index of the first `satisfy` char that is unquoted, at
 * brace-level 0 and after a comma/.. was seen (for '}'), or len. */
static size_t brace_gobble(const char* text, size_t len, size_t indx, int satisfy, int* etype)
{
        size_t i = indx;
        int quoted = 0, pass_next = 0, level = 0;
        int commas = (satisfy == '}') ? 0 : 1;
        int btype = 0;
        while (i < len) {
                char c = text[i];
                if (pass_next) {
                        pass_next = 0;
                        i++;
                        continue;
                }
                if (c == '\\' && (quoted == 0 || quoted == '"' || quoted == '`')) {
                        pass_next = 1;
                        i++;
                        continue;
                }
                if (c == '$' && i + 1 < len && text[i + 1] == '{' && quoted != '\'') {
                        pass_next = 1; /* skip the '{' */
                        i++;
                        if (quoted == 0)
                                level++;
                        continue;
                }
                if (quoted) {
                        if (c == quoted)
                                quoted = 0;
                        i++;
                        continue;
                }
                if (c == '"' || c == '\'' || c == '`') {
                        quoted = c;
                        i++;
                        continue;
                }
                if ((c == '$' || c == '<' || c == '>') && i + 1 < len && text[i + 1] == '(') {
                        const char* q = scan_skip_group(text + i + 2, text + len, '(', ')');
                        i = (size_t)(q - text);
                        continue;
                }
                if (c == satisfy && level == 0 && quoted == 0 && commas > 0) {
                        if (c == '{' && (!i || brace_ws(text[i - 1])) &&
                            (i + 1 >= len || brace_ws(text[i + 1]) || text[i + 1] == '}')) {
                                i++;
                                continue;
                        }
                        break;
                }
                if (c == '{') {
                        level++;
                } else if (c == '}' && level) {
                        level--;
                } else if (satisfy == '}' && c == ',' && level == 0) {
                        btype = 1;
                        commas++;
                } else if (satisfy == '}' && i + 1 < len && text[i] == '.' && text[i + 1] == '.' &&
                           level == 0 && btype == 0 && (i + 2 >= len || text[i + 2] != (char)satisfy)) {
                        btype = 2;
                        commas++;
                }
                i++;
        }
        if (etype)
                *etype = btype;
        return i;
}

/* split [start,end) at top-level ',' or ".." using the same state machine */
static void split_amble(const char* text, size_t start, size_t end, int dotdot, strvec* parts)
{
        size_t seg = start;
        size_t i = start;
        int quoted = 0, pass_next = 0, level = 0;
        while (i < end) {
                char c = text[i];
                if (pass_next) {
                        pass_next = 0;
                        i++;
                        continue;
                }
                if (c == '\\' && (quoted == 0 || quoted == '"' || quoted == '`')) {
                        pass_next = 1;
                        i++;
                        continue;
                }
                if (c == '$' && i + 1 < end && text[i + 1] == '{' && quoted != '\'') {
                        pass_next = 1;
                        i++;
                        if (quoted == 0)
                                level++;
                        continue;
                }
                if (quoted) {
                        if (c == quoted)
                                quoted = 0;
                        i++;
                        continue;
                }
                if (c == '"' || c == '\'' || c == '`') {
                        quoted = c;
                        i++;
                        continue;
                }
                if ((c == '$' || c == '<' || c == '>') && i + 1 < end && text[i + 1] == '(') {
                        i = (size_t)(scan_skip_group(text + i + 2, text + end, '(', ')') - text);
                        continue;
                }
                if (c == '{') {
                        level++;
                        i++;
                        continue;
                }
                if (c == '}' && level) {
                        level--;
                        i++;
                        continue;
                }
                if (level == 0) {
                        if (!dotdot && c == ',') {
                                sv_push(parts, xstrndup(text + seg, i - seg));
                                seg = i + 1;
                                i++;
                                continue;
                        }
                        if (dotdot && c == '.' && i + 1 < end && text[i + 1] == '.') {
                                sv_push(parts, xstrndup(text + seg, i - seg));
                                seg = i + 2;
                                i += 2;
                                continue;
                        }
                }
                i++;
        }
        sv_push(parts, xstrndup(text + seg, end - seg));
}

/* legacy evil brace implementation kept for reference;
 * the active one is src/brace.c (ported from sh-dev brace11). */
static void brace_expand_rec(const char* text, size_t len, strvec* out, int depth, int* count)
    __attribute__((unused));

static void brace_expand_add(const char* text, size_t len, strvec* out, int depth, int* count)
{
        if (depth > 32) {
                sv_push(out, xstrndup(text, len));
                (*count)++;
                return;
        }
        brace_expand_rec(text, len, out, depth, count);
}

static int try_sequence(const char* body, size_t n, strvec* parts)
{
        strvec segs;
        sv_init(&segs);
        split_amble(body, 0, n, 1, &segs);
        if (segs.len != 2 && segs.len != 3) {
                sv_free(&segs);
                return 0;
        }
        const char* a = segs.v[0];
        const char* b = segs.v[1];
        const char* st = segs.len == 3 ? segs.v[2] : NULL;
        size_t alen = strlen(a), blen = strlen(b);
        long long ia, ib, istep = 1;
        int has_step = 0;
        if (parse_int_exact(a, alen, &ia) && parse_int_exact(b, blen, &ib)) {
                if (st) {
                        long long sv;
                        if (!parse_int_exact(st, strlen(st), &sv)) {
                                sv_free(&segs);
                                return 0;
                        }
                        has_step = 1;
                        istep = sv;
                }
                if (!has_step)
                        istep = (ia <= ib) ? 1 : -1;
                if (istep == 0) {
                        sv_free(&segs);
                        return 0;
                }
                int width = 0;
                if ((alen > 1 && a[0] == '0') || (alen > 2 && a[0] == '-' && a[1] == '0') ||
                    (blen > 1 && b[0] == '0') || (blen > 2 && b[0] == '-' && b[1] == '0'))
                        width = (int)(alen > blen ? alen : blen);
                long long cnt = 0;
                for (long long v = ia; (istep > 0) ? (v <= ib) : (v >= ib); v += istep) {
                        char buf[64];
                        if (width)
                                snprintf(buf, sizeof(buf), "%0*lld", width, v);
                        else
                                snprintf(buf, sizeof(buf), "%lld", v);
                        sv_push(parts, xstrdup(buf));
                        cnt++;
                }
                sv_free(&segs);
                return cnt > 0;
        }
        if (alen == 1 && blen == 1) {
                char ca = a[0], cb = b[0];
                int step;
                if (st) {
                        long long sv;
                        if (!parse_int_exact(st, strlen(st), &sv)) {
                                sv_free(&segs);
                                return 0;
                        }
                        step = (int)sv;
                } else {
                        step = (ca <= cb) ? 1 : -1;
                }
                if (step == 0) {
                        sv_free(&segs);
                        return 0;
                }
                long long cnt = 0;
                for (int v = ca; step > 0 ? v <= cb : v >= cb; v += step) {
                        char buf[2] = {(char)v, 0};
                        sv_push(parts, xstrdup(buf));
                        cnt++;
                }
                sv_free(&segs);
                return cnt > 0;
        }
        sv_free(&segs);
        return 0;
}

static void brace_expand_rec(const char* text, size_t len, strvec* out, int depth, int* count)
{
        size_t search = 0;
        while (search < len) {
                size_t open = brace_gobble(text, len, search, '{', NULL);
                if (open >= len)
                        break;
                size_t j = open + 1;
                int etype = 0;
                size_t close = brace_gobble(text, len, j, '}', &etype);
                if (close >= len) {
                        search = open + 1;
                        continue;
                }
                strvec parts;
                sv_init(&parts);
                int ok;
                if (etype == 2) {
                        ok = try_sequence(text + open + 1, close - open - 1, &parts);
                } else {
                        split_amble(text, open + 1, close, 0, &parts);
                        ok = parts.len > 1;
                }
                if (!ok) {
                        sv_free(&parts);
                        search = open + 1;
                        continue;
                }
                for (size_t k = 0; k < parts.len; k++) {
                        strbuf b;
                        sb_init(&b);
                        sb_putn(&b, text, open);
                        sb_puts(&b, parts.v[k]);
                        sb_putn(&b, text + close + 1, len - close - 1);
                        char* nt = sb_finish(&b);
                        brace_expand_add(nt, strlen(nt), out, depth + 1, count);
                        free(nt);
                }
                sv_free(&parts);
                return;
        }
        sv_push(out, xstrndup(text, len));
        (*count)++;
}

/* ================= pval ================= */

typedef struct pval {
        char** v;
        intmax_t* idx; /* index of each element (arrays) */
        int indexed;   /* idx carries array indices */
        size_t n;
        size_t cap;
} pval;

static void pval_grow(pval* p)
{
        if (p->n == p->cap) {
                p->cap = p->cap ? p->cap * 2 : 4;
                p->v = xrealloc(p->v, p->cap * sizeof(char*));
                p->idx = xrealloc(p->idx, p->cap * sizeof(intmax_t));
        }
}

static void pval_push(pval* p, const char* s)
{
        pval_grow(p);
        p->idx[p->n] = (intmax_t)p->n;
        p->v[p->n++] = xstrdup(s ? s : "");
}

/* push with an array index; marks the whole pval as indexed */
static void pval_push_idx(pval* p, const char* s, intmax_t idx)
{
        if (!p->indexed) {
                p->indexed = 1;
                for (size_t i = 0; i < p->n; i++)
                        p->idx[i] = (intmax_t)i;
        }
        pval_grow(p);
        p->idx[p->n] = idx;
        p->v[p->n++] = xstrdup(s ? s : "");
}

static void pval_push_owned(pval* p, char* s)
{
        pval_grow(p);
        p->idx[p->n] = (intmax_t)p->n;
        p->v[p->n++] = s;
}

static void pval_set(pval* p, size_t i, char* owned)
{
        free(p->v[i]);
        p->v[i] = owned;
}

static void pval_free(pval* p)
{
        for (size_t i = 0; i < p->n; i++)
                free(p->v[i]);
        free(p->v);
        free(p->idx);
        memset(p, 0, sizeof(*p));
}

static int pval_null(pval* p)
{
        if (p->n == 0)
                return 1;
        if (p->n == 1 && !p->v[0][0])
                return 1;
        return 0;
}

/* ================= expansion context ================= */

typedef struct expctx {
        shell* sh;
        xfields* xf;
        int in_dq;
        int depth;
        int tilde_next;
        int assign_mode;
        int no_procsub;
        int force_dq; /* every part is treated as quoted (inside "${...}") */
        int oparg;    /* expanding a ${x:-word} operand: literals may split */
} expctx;

static void register_procsub_fd(shell* sh, int fd)
{
        if (fd >= 0 && sh->procsub_n < (int)(sizeof(sh->procsub_fds) / sizeof(sh->procsub_fds[0])))
                sh->procsub_fds[sh->procsub_n++] = fd;
}

static void expand_text(expctx* e, const char* p, const char* end);

/* $- : the enabled flags in bash's table order */
static char* option_string(shell* sh)
{
        strbuf b;
        sb_init(&b);
        if (sh->opt_allexport)
                sb_putc(&b, 'a');
        if (sh->opt_notify)
                sb_putc(&b, 'b');
        if (sh->opt_errexit)
                sb_putc(&b, 'e');
        if (sh->opt_noglob)
                sb_putc(&b, 'f');
        if (sh->opt_hashall)
                sb_putc(&b, 'h');
        if (sh->interactive)
                sb_putc(&b, 'i');
        /* k, p, r, H are not tracked */
        if (sh->opt_monitor)
                sb_putc(&b, 'm');
        if (sh->opt_noexec)
                sb_putc(&b, 'n');
        if (sh->opt_onecmd)
                sb_putc(&b, 't');
        if (sh->opt_nounset)
                sb_putc(&b, 'u');
        if (sh->opt_verbose)
                sb_putc(&b, 'v');
        if (sh->opt_xtrace)
                sb_putc(&b, 'x');
        if (sh->opt_braceexpand)
                sb_putc(&b, 'B');
        if (sh->opt_noclobber)
                sb_putc(&b, 'C');
        if (sh->opt_errtrace)
                sb_putc(&b, 'E');
        if (sh->opt_physical)
                sb_putc(&b, 'P');
        if (sh->opt_functrace)
                sb_putc(&b, 'T');
        if (sh->mode_c)
                sb_putc(&b, 'c');
        if (sh->mode_s)
                sb_putc(&b, 's');
        return sb_finish(&b);
}

/* ================= parameter references ================= */

typedef SH_PARAM_REF pref;

static pval get_named(shell* sh, const char* name, const char* sub, int* at, int* star);

static void assign_named(shell* sh, pref* r, const char* value)
{
        if (!strcmp(r->name, "@") || !strcmp(r->name, "*"))
                return;
        if (r->has_sub && (!strcmp(r->sub, "@") || !strcmp(r->sub, "*")))
                return;
        var* v = var_set(sh->scope, r->name);
        if (r->has_sub) {
                if (v->attrs & V_ASSOC) {
                        char* key = expand_to_string(sh, r->sub);
                        var_assoc_set(v, key, value);
                        free(key);
                } else {
                        int err = 0;
                        char* subexp = expand_to_string(sh, r->sub);
                        intmax_t idx = arith_eval(sh, subexp, &err);
                        if (err)
                                sh_error(sh, 1, "bad array subscript: %s", subexp);
                        free(subexp);
                        if (idx < 0)
                                idx += var_array_max(v) + 1;
                        if (idx < 0)
                                sh_error(sh, 1, "%s: bad array subscript", r->name);
                        var_array_set(v, (size_t)idx, value);
                }
        } else if (v->attrs & V_ARRAY) {
                var_array_set(v, 0, value);
        } else if (v->attrs & V_ASSOC) {
                var_assoc_set(v, "0", value);
        } else {
                free(v->value);
                v->value = xstrdup(value);
        }
}

static void collect_prefix_names(shell* sh, const char* prefix, pval* out)
{
        size_t plen = strlen(prefix);
        strvec names;
        sv_init(&names);
        for (var_scope* s = sh->scope; s; s = s->parent) {
                for (size_t i = 0; i < s->nbuckets; i++) {
                        for (var* v = s->buckets[i]; v; v = v->next) {
                                if (strncmp(v->name, prefix, plen) != 0)
                                        continue;
                                int dup = 0;
                                for (size_t k = 0; k < names.len; k++)
                                        if (!strcmp(names.v[k], v->name)) {
                                                dup = 1;
                                                break;
                                        }
                                if (!dup)
                                        sv_push(&names, xstrdup(v->name));
                        }
                }
        }
        /* sort for determinism */
        for (size_t i = 0; i < names.len; i++)
                for (size_t j = i + 1; j < names.len; j++)
                        if (strcmp(names.v[i], names.v[j]) > 0) {
                                char* t = names.v[i];
                                names.v[i] = names.v[j];
                                names.v[j] = t;
                        }
        for (size_t i = 0; i < names.len; i++)
                pval_push_owned(out, names.v[i]);
        free(names.v);
}

static pval get_named(shell* sh, const char* name, const char* sub, int* at, int* star)
{
        pval r = {0};
        *at = *star = 0;
        if ((!strcmp(name, "BASH_ARGC") || !strcmp(name, "BASH_ARGV")) &&
            !sh->shopt_extdebug)
                return r; /* only available with extdebug (bash) */
        if (sub) {
                if (!strcmp(sub, "@"))
                        *at = 1;
                else if (!strcmp(sub, "*"))
                        *star = 1;
        } else {
                if (!strcmp(name, "@"))
                        *at = 1;
                else if (!strcmp(name, "*"))
                        *star = 1;
        }

        if (*at || *star) {
                if (!sub && (!strcmp(name, "@") || !strcmp(name, "*"))) {
                        for (int i = 0; i < sh->argc; i++)
                                pval_push(&r, sh->argv[i]);
                        return r;
                }
                var* v = var_find(sh->scope, name);
                if (!v || (v->attrs & V_NAMEREF))
                        return r;
                if (v->attrs & V_ASSOC) {
                        for (size_t i = 0; i < v->assoc_len; i++)
                                pval_push(&r, v->assoc[i].val);
                } else if (v->attrs & V_ARRAY) {
                        var_array_iter it;
                        intmax_t ai;
                        char* av;
                        var_array_iter_init(&it, v);
                        while (var_array_iter_next(&it, &ai, &av))
                                pval_push_idx(&r, av, ai);
                } else if (v->value) {
                        pval_push(&r, v->value);
                }
                return r;
        }

        if (!sub && !strcmp(name, "LINENO")) {
                /* always dynamic: the line of the command being executed,
                 * or the triggering line inside a trap */
                int line = sh->trap_lineno > 0 ? sh->trap_lineno : sh->current_line;
                char lbuf[32];
                snprintf(lbuf, sizeof(lbuf), "%d", line > 0 ? line : 0);
                pval_push(&r, lbuf);
                return r;
        }
        if (!sub && !strcmp(name, "BASHOPTS")) {
                strvec opts;
                sv_init(&opts);
                shopt_all(sh, &opts);
                strbuf b;
                sb_init(&b);
                for (size_t i = 0; i < opts.len; i++) {
                        if (i)
                                sb_putc(&b, ':');
                        sb_puts(&b, opts.v[i]);
                }
                sv_free(&opts);
                pval_push_owned(&r, sb_finish(&b));
                return r;
        }
        if (!sub && !strcmp(name, "SHELLOPTS")) {
                strvec opts;
                sv_init(&opts);
                setopt_all(sh, &opts);
                strbuf b;
                sb_init(&b);
                for (size_t i = 0; i < opts.len; i++) {
                        if (i)
                                sb_putc(&b, ':');
                        sb_puts(&b, opts.v[i]);
                }
                sv_free(&opts);
                pval_push_owned(&r, sb_finish(&b));
                return r;
        }
        if (!sub) {
                if (!strcmp(name, "?")) {
                        pval_push(&r, itoa_s(sh->last_status));
                        return r;
                }
                if (!strcmp(name, "$")) {
                        pval_push(&r, itoa_s(sh->shell_pid));
                        return r;
                }
                if (!strcmp(name, "!")) {
                        if (sh->last_bg_pid > 0)
                                pval_push(&r, itoa_s(sh->last_bg_pid));
                        return r;
                }
                if (!strcmp(name, "#")) {
                        pval_push(&r, itoa_s(sh->argc));
                        return r;
                }
                if (!strcmp(name, "-")) {
                        char* s = option_string(sh);
                        pval_push_owned(&r, s);
                        return r;
                }
                if (!strcmp(name, "_")) {
                        /* a real variable (e.g. for-loop variable) wins */
                        var* uv = var_find(sh->scope, "_");
                        if (uv && uv->value)
                                pval_push(&r, uv->value);
                        else if (sh->last_arg)
                                pval_push(&r, sh->last_arg);
                        return r;
                }
                if (!strcmp(name, "0")) {
                        pval_push(&r, sh->argv0 ? sh->argv0 : "evil");
                        return r;
                }
                if (name[0] && strspn(name, "0123456789") == strlen(name)) {
                        long idx = strtol(name, NULL, 10);
                        if (idx > 0 && idx <= sh->argc)
                                pval_push(&r, sh->argv[idx - 1]);
                        return r;
                }
                /* RANDOM and SECONDS stay dynamic even when assigned */
                if (!strcmp(name, "RANDOM")) {
                        sh->rand_state = sh->rand_state * 1103515245u + 12345u;
                        pval_push(&r, itoa_s((sh->rand_state >> 16) & 0x7fff));
                        return r;
                }
                if (!strcmp(name, "SECONDS")) {
                        pval_push(&r, itoa_s((intmax_t)(time(NULL) - sh->start_time)));
                        return r;
                }
                var* v = var_find(sh->scope, name);
                if (!v) {
                        if (!strcmp(name, "LINENO")) {
                                pval_push(&r, "0");
                                return r;
                        }
                        if (!strcmp(name, "PPID")) {
                                pval_push(&r, itoa_s(getppid()));
                                return r;
                        }
                        if (!strcmp(name, "BASHPID")) {
                                pval_push(&r, itoa_s(getpid()));
                                return r;
                        }
                        if (!strcmp(name, "UID")) {
                                pval_push(&r, itoa_s(getuid()));
                                return r;
                        }
                        if (!strcmp(name, "EUID")) {
                                pval_push(&r, itoa_s(geteuid()));
                                return r;
                        }
                        if (!strcmp(name, "EPOCHSECONDS")) {
                                pval_push(&r, itoa_s((intmax_t)time(NULL)));
                                return r;
                        }
                }
        }

        char* rsub = NULL;
        var* v = var_resolve(sh->scope, name, sub, &rsub);
        if (!v || (v->attrs & V_NAMEREF)) {
                free(rsub);
                return r;
        }
        const char* usub = rsub ? rsub : sub;

        /* a nameref target may itself carry @ or * */
        if (usub && !strcmp(usub, "@"))
                *at = 1;
        else if (usub && !strcmp(usub, "*"))
                *star = 1;
        if ((*at || *star) && v) {
                if (v->attrs & V_ASSOC) {
                        for (size_t i = 0; i < v->assoc_len; i++)
                                pval_push(&r, v->assoc[i].val);
                } else if (v->attrs & V_ARRAY) {
                        var_array_iter it;
                        intmax_t ai;
                        char* av;
                        var_array_iter_init(&it, v);
                        while (var_array_iter_next(&it, &ai, &av))
                                pval_push_idx(&r, av, ai);
                } else if (v->value) {
                        pval_push(&r, v->value);
                }
                free(rsub);
                return r;
        }

        if (usub) {
                if (v->attrs & V_ASSOC) {
                        char* key = expand_to_string(sh, usub);
                        char* val = var_assoc_get(v, key);
                        if (val)
                                pval_push(&r, val);
                        free(key);
                } else {
                        int err = 0;
                        char* subexp = expand_to_string(sh, usub);
                        intmax_t idx = arith_eval(sh, subexp, &err);
                        if (err)
                                sh_error(sh, 1, "bad array subscript: %s", subexp);
                        free(subexp);
                        if (v->attrs & V_ARRAY) {
                                char* av = var_array_get(v, idx);
                                if (av)
                                        pval_push(&r, av);
                        } else if (idx == 0 && v->value) {
                                pval_push(&r, v->value);
                        }
                }
                free(rsub);
                return r;
        }

        if (v->attrs & V_ARRAY) {
                char* av = var_array_get(v, 0);
                if (av)
                        pval_push(&r, av);
        } else if (v->attrs & V_ASSOC) {
                char* val = var_assoc_get(v, "0");
                if (val)
                        pval_push(&r, val);
        } else if (v->value) {
                pval_push(&r, v->value);
        }
        free(rsub);
        return r;
}

/* ================= pattern operations ================= */

static int match_exact(shell* sh, const char* pat, const unsigned char* q, const char* s, size_t n)
{
        return sh->shopt_extglob ? sh_match_extglob_n(pat, q, s, n)
                                 : sh_match_n(pat, q, s, n);
}

/* index of OFF in the boundary table, SIZE_MAX if it is not a boundary */
static size_t bd_find(const size_t* bd, size_t nb, size_t off)
{
        size_t lo = 0, hi = nb;
        while (lo < hi) {
                size_t mid = (lo + hi) / 2;
                if (bd[mid] < off)
                        lo = mid + 1;
                else
                        hi = mid;
        }
        return lo < nb && bd[lo] == off ? lo : SIZE_MAX;
}

/* a pattern with no unquoted magic */
static int pat_literal(const char* pat, const unsigned char* q)
{
        for (size_t i = 0; pat[i]; i++) {
                if (q[i])
                        continue;
                if (strchr("*?[\\", pat[i]))
                        return 0;
                if (strchr("@+!?", pat[i]) && pat[i + 1] == '(')
                        return 0;
        }
        return 1;
}

/* byte offsets of every character boundary: nchars+1 entries */
static size_t* char_boundaries(const char* s, size_t* count_out)
{
        size_t n = mb_str_len(s);
        size_t* b = xmalloc((n + 1) * sizeof(size_t));
        b[0] = 0;
        size_t off = 0;
        for (size_t i = 0; i < n; i++) {
                off += mb_char_bytes(s + off);
                b[i + 1] = off;
        }
        *count_out = n + 1;
        return b;
}

static void remove_prefix(shell* sh, char** sp, const char* pat, const unsigned char* q, int longest)
{
        char* s = *sp;
        size_t nb;
        size_t* bd = char_boundaries(s, &nb);
        size_t best = SIZE_MAX;
        if (longest) {
                for (size_t i = nb; i-- > 0;)
                        if (match_exact(sh, pat, q, s, bd[i])) {
                                best = bd[i];
                                break;
                        }
        } else {
                for (size_t i = 0; i < nb; i++)
                        if (match_exact(sh, pat, q, s, bd[i])) {
                                best = bd[i];
                                break;
                        }
        }
        free(bd);
        if (best == SIZE_MAX || best == 0)
                return;
        char* n = xstrdup(s + best);
        free(s);
        *sp = n;
}

static void remove_suffix(shell* sh, char** sp, const char* pat, const unsigned char* q, int longest)
{
        char* s = *sp;
        size_t nb;
        size_t* bd = char_boundaries(s, &nb);
        size_t total = bd[nb - 1];
        size_t best = SIZE_MAX;
        if (longest) {
                for (size_t i = 0; i < nb; i++)
                        if (match_exact(sh, pat, q, s + bd[i], total - bd[i])) {
                                best = bd[i];
                                break;
                        }
        } else {
                for (size_t i = nb; i-- > 0;)
                        if (match_exact(sh, pat, q, s + bd[i], total - bd[i])) {
                                best = bd[i];
                                break;
                        }
        }
        free(bd);
        if (best == SIZE_MAX || best == total)
                return;
        char* n = xstrndup(s, best);
        free(s);
        *sp = n;
}

static void sb_put_repl(strbuf* out, const char* repl, const char* match, size_t mlen)
{
        /* bash's strcreplace(): \& is a literal &, \\ a literal backslash,
         * an unescaped & is the match. Other backslashes are literal (they
         * may come from a variable value). */
        for (const char* p = repl; *p; p++) {
                if (*p == '\\' && (p[1] == '&' || p[1] == '\\')) {
                        sb_putc(out, p[1]);
                        p++;
                } else if (*p == '&') {
                        sb_putn(out, match, mlen);
                } else {
                        sb_putc(out, *p);
                }
        }
}

static void replace_pat(shell* sh, char** sp, const char* pat, const unsigned char* q,
                        const char* repl, int global, int mode)
{
        char* s = *sp;
        size_t nb;
        size_t* bd = char_boundaries(s, &nb);
        size_t total = bd[nb - 1];
        strbuf out;
        sb_init(&out);

        if (mode == 1) { /* prefix */
                size_t best = SIZE_MAX;
                for (size_t i = nb; i-- > 0;)
                        if (match_exact(sh, pat, q, s, bd[i])) {
                                best = bd[i];
                                break;
                        }
                if (best != SIZE_MAX) {
                        sb_put_repl(&out, repl, s, best);
                        sb_puts(&out, s + best);
                        free(s);
                        free(bd);
                        *sp = sb_finish(&out);
                        return;
                }
                sb_free(&out);
                free(bd);
                return;
        }
        if (mode == 2) { /* suffix */
                size_t best = SIZE_MAX;
                for (size_t i = 0; i < nb; i++)
                        if (match_exact(sh, pat, q, s + bd[i], total - bd[i])) {
                                best = bd[i];
                                break;
                        }
                if (best != SIZE_MAX) {
                        sb_putn(&out, s, best);
                        sb_put_repl(&out, repl, s + best, total - best);
                        free(s);
                        free(bd);
                        *sp = sb_finish(&out);
                        return;
                }
                sb_free(&out);
                free(bd);
                return;
        }

        size_t ci = 0;
        int changed = 0;
        int literal = pat_literal(pat, q);
        size_t plen = literal ? strlen(pat) : 0;
        while (ci < nb - 1) {
                size_t i = bd[ci];
                size_t mcj = 0;
                if (literal) {
                        /* only one end can match */
                        size_t cj = bd_find(bd, nb, i + plen);
                        if (cj != SIZE_MAX && cj > ci && match_exact(sh, pat, q, s + i, plen))
                                mcj = cj;
                } else {
                        for (size_t cj = nb - 1; cj > ci; cj--)
                                if (match_exact(sh, pat, q, s + i, bd[cj] - i)) {
                                        mcj = cj;
                                        break;
                                }
                }
                if (mcj) {
                        sb_put_repl(&out, repl, s + i, bd[mcj] - i);
                        ci = mcj;
                        changed = 1;
                        if (!global) {
                                sb_puts(&out, s + bd[ci]);
                                break;
                        }
                } else {
                        sb_putn(&out, s + i, bd[ci + 1] - i);
                        ci++;
                }
        }
        if (!changed) {
                sb_free(&out);
                free(bd);
                return;
        }
        free(s);
        free(bd);
        *sp = sb_finish(&out);
}

static char* attr_letters(var* v)
{
        char buf[16];
        int n = 0;
        int a = v->attrs;
        if (a & V_ASSOC)
                buf[n++] = 'A';
        else if (a & V_ARRAY)
                buf[n++] = 'a';
        if (a & V_INTEGER)
                buf[n++] = 'i';
        if (a & V_LOWER)
                buf[n++] = 'l';
        if (a & V_NAMEREF)
                buf[n++] = 'n';
        if (a & V_READONLY)
                buf[n++] = 'r';
        if (a & V_UPPER)
                buf[n++] = 'u';
        if (a & V_EXPORT)
                buf[n++] = 'x';
        buf[n] = 0;
        return xstrdup(buf);
}

/* ================= append expanded values ================= */

static void append_pval(expctx* e, pval* v, int at, int star)
{
        if (at) {
                if (v->n == 0)
                        return;
                for (size_t i = 0; i < v->n; i++) {
                        if (i > 0)
                                xf_break(e->xf);
                        xf_puts(e->xf, v->v[i], e->in_dq);
                        if (e->in_dq)
                                xf_mark_quoted(e->xf);
                }
                return;
        }
        if (star) {
                const char* ifs = shell_ifs(e->sh);
                char isep[2] = {ifs[0], 0};
                char* j = join_vals(v->v, v->n, isep);
                xf_puts(e->xf, j, e->in_dq);
                if (e->in_dq)
                        xf_mark_quoted(e->xf);
                free(j);
                return;
        }
        if (v->n == 1) {
                /* common scalar case: no join copy */
                xf_puts(e->xf, v->v[0], e->in_dq);
        } else {
                char* j = join_vals(v->v, v->n, "");
                xf_puts(e->xf, j, e->in_dq);
                free(j);
        }
        if (e->in_dq)
                xf_mark_quoted(e->xf);
}

/* ================= parameter expansion ================= */

static void check_nounset(expctx* e, const char* name, const char* inner, size_t n,
                          size_t op_start, pval* v, int at, int star);

static void expand_param(expctx* e, const char* inner, size_t n, int terminated);

static int top_level_colon(const char* s, size_t n, size_t from)
{
        int depth = 0;
        int ternary = 0;
        size_t i = from;
        while (i < n) {
                char c = s[i];
                if (c == '\\' && i + 1 < n) {
                        i += 2;
                        continue;
                }
                if (c == '\'' || c == '"') {
                        const char* q = (c == '\'') ? scan_skip_sq(s + i, s + n) : scan_skip_dq(s + i, s + n);
                        i = (size_t)(q - s);
                        continue;
                }
                if (c == '$' && i + 1 < n) {
                        const char* q = scan_skip_dollar(s + i, s + n);
                        i = (size_t)(q - s);
                        continue;
                }
                if (c == '[') {
                        depth++;
                } else if (c == ']') {
                        depth--;
                } else if (c == '?' && depth == 0) {
                        ternary++;
                } else if (c == ':' && depth == 0) {
                        if (ternary > 0)
                                ternary--; /* the colon of a ?: pair */
                        else
                                return (int)i;
                }
                i++;
        }
        return -1;
}

static char* oparg_string(expctx* e, word* argword, const char* fallback, size_t n)
{
        if (argword)
                return expand_word_to_string_ir(e->sh, argword);
        char* t = xstrndup(fallback, n);
        char* r = expand_to_string(e->sh, t);
        free(t);
        return r;
}

static char* oparg_pattern(expctx* e, word* argword, const char* fallback, size_t n,
                           unsigned char** q)
{
        if (argword)
                return expand_pattern_word(e->sh, argword, q);
        char* t = xstrndup(fallback, n);
        char* r = expand_pattern(e->sh, t, q);
        free(t);
        return r;
}

/* convert one multibyte character (upper/lower); *adv = bytes consumed */
static char* mb_convert_char(const char* p, size_t* adv, int upper)
{
        mbstate_t st;
        memset(&st, 0, sizeof(st));
        wchar_t wc;
        size_t r = mbrtowc(&wc, p, MB_CUR_MAX, &st);
        if (r == (size_t)-1 || r == (size_t)-2 || r == 0) {
                *adv = 1;
                char* o = xmalloc(2);
                o[0] = upper ? (char)toupper((unsigned char)*p) : (char)tolower((unsigned char)*p);
                o[1] = 0;
                return o;
        }
        *adv = r;
        wchar_t nwc = upper ? towupper(wc) : towlower(wc);
        char tmp[MB_LEN_MAX * 2];
        mbstate_t ost;
        memset(&ost, 0, sizeof(ost));
        size_t w = wcrtomb(tmp, nwc, &ost);
        if (w == (size_t)-1)
                return xstrndup(p, r);
        tmp[w] = 0;
        return xstrdup(tmp);
}

static char* case_convert_str(const char* s, int upper, int all)
{
        strbuf b;
        sb_init(&b);
        const char* p = s;
        while (*p) {
                size_t used = 0;
                char* conv = mb_convert_char(p, &used, upper);
                sb_puts(&b, conv);
                free(conv);
                p += used;
                if (!all) {
                        sb_puts(&b, p);
                        break;
                }
        }
        return sb_finish(&b);
}

/* $'...' style quoting for values with control characters */
static char* ansi_c_quote(const char* s)
{
        strbuf b;
        sb_init(&b);
        sb_puts(&b, "$'");
        for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
                switch (*p) {
                case '\n':
                        sb_puts(&b, "\\n");
                        break;
                case '\t':
                        sb_puts(&b, "\\t");
                        break;
                case '\r':
                        sb_puts(&b, "\\r");
                        break;
                case '\a':
                        sb_puts(&b, "\\a");
                        break;
                case '\b':
                        sb_puts(&b, "\\b");
                        break;
                case '\f':
                        sb_puts(&b, "\\f");
                        break;
                case '\v':
                        sb_puts(&b, "\\v");
                        break;
                case '\\':
                        sb_puts(&b, "\\\\");
                        break;
                case '\'':
                        sb_puts(&b, "\\'");
                        break;
                default:
                        if (*p < 0x20 || *p == 0x7f)
                                sb_printf(&b, "\\%03o", *p);
                        else
                                sb_putc(&b, *p);
                }
        }
        sb_puts(&b, "'");
        return sb_finish(&b);
}

static void sb_dq_escape(strbuf* b, const char* s)
{
        for (; *s; s++) {
                if (*s == '"' || *s == '\\' || *s == '$' || *s == '`')
                        sb_putc(b, '\\');
                sb_putc(b, *s);
        }
}

static void sb_sq_quote(strbuf* b, const char* s)
{
        sb_putc(b, '\'');
        for (; *s; s++) {
                if (*s == '\'')
                        sb_puts(b, "'\\''");
                else
                        sb_putc(b, *s);
        }
        sb_putc(b, '\'');
}

/* declare-style rendering for ${var@A} */
static char* param_declaration(const char* name, var* vv)
{
        strbuf b;
        sb_init(&b);
        char attrs[16];
        attrs[0] = 0;
        if (vv) {
                char* al = attr_letters(vv);
                snprintf(attrs, sizeof(attrs), "%s", al);
                free(al);
        }
        if (!vv) {
                sb_printf(&b, "%s=", name);
                sb_sq_quote(&b, "");
        } else if (vv->attrs & V_ASSOC) {
                sb_printf(&b, "declare -%s %s", attrs, name);
        } else if (vv->attrs & V_ARRAY) {
                sb_printf(&b, "declare -%s %s=(", attrs, name);
                int first = 1;
                var_array_iter it;
                intmax_t ai;
                char* av;
                var_array_iter_init(&it, vv);
                while (var_array_iter_next(&it, &ai, &av)) {
                        if (!first)
                                sb_putc(&b, ' ');
                        first = 0;
                        sb_printf(&b, "[%jd]=\"", ai);
                        sb_dq_escape(&b, av);
                        sb_putc(&b, '"');
                }
                sb_puts(&b, ")");
        } else if (!attrs[0]) {
                sb_printf(&b, "%s=", name);
                sb_sq_quote(&b, vv->value ? vv->value : "");
        } else {
                sb_printf(&b, "declare -%s %s=\"", attrs, name);
                sb_dq_escape(&b, vv->value ? vv->value : "");
                sb_putc(&b, '"');
        }
        return sb_finish(&b);
}

/* key/value rendering for ${var@K} */
static char* param_kv(var* vv)
{
        strbuf b;
        sb_init(&b);
        if (!vv)
                return sb_finish(&b);
        int first = 1;
        if (vv->attrs & V_ASSOC) {
                for (size_t i = 0; i < vv->assoc_len; i++) {
                        if (!first)
                                sb_putc(&b, ' ');
                        first = 0;
                        sb_printf(&b, "%s \"", vv->assoc[i].key);
                        sb_dq_escape(&b, vv->assoc[i].val);
                        sb_putc(&b, '"');
                }
        } else if (vv->attrs & V_ARRAY) {
                var_array_iter it;
                intmax_t ai;
                char* av;
                var_array_iter_init(&it, vv);
                while (var_array_iter_next(&it, &ai, &av)) {
                        if (!first)
                                sb_putc(&b, ' ');
                        first = 0;
                        sb_printf(&b, "%jd \"", ai);
                        sb_dq_escape(&b, av);
                        sb_putc(&b, '"');
                }
        } else if (vv->value) {
                sb_printf(&b, "0 \"");
                sb_dq_escape(&b, vv->value);
                sb_putc(&b, '"');
        }
        return sb_finish(&b);
}

/* basic prompt-string expansion for ${var@P} */
static char* prompt_expand(shell* sh, const char* s)
{
        strbuf b;
        sb_init(&b);
        char host[256] = "";
        gethostname(host, sizeof(host));
        for (const char* p = s; *p; p++) {
                if (*p != '\\' || !p[1]) {
                        sb_putc(&b, *p);
                        continue;
                }
                p++;
                switch (*p) {
                case 'u': {
                        const char* u = var_get_str(sh->scope, "USER");
                        sb_puts(&b, u ? u : "");
                        break;
                }
                case 'h':
                case 'H': {
                        char h[256];
                        snprintf(h, sizeof(h), "%s", host);
                        if (*p == 'h') {
                                char* dot = strchr(h, '.');
                                if (dot)
                                        *dot = 0;
                        }
                        sb_puts(&b, h);
                        break;
                }
                case 'w':
                case 'W': {
                        const char* pwd = var_get_str(sh->scope, "PWD");
                        if (!pwd)
                                pwd = ".";
                        const char* home = var_get_str(sh->scope, "HOME");
                        strbuf t;
                        sb_init(&t);
                        if (home && *home && !strncmp(pwd, home, strlen(home)))
                                sb_printf(&t, "~%s", pwd + strlen(home));
                        else
                                sb_puts(&t, pwd);
                        char* full = sb_finish(&t);
                        if (*p == 'W') {
                                char* slash = strrchr(full, '/');
                                sb_puts(&b, slash && slash[1] ? slash + 1 : full);
                        } else {
                                sb_puts(&b, full);
                        }
                        free(full);
                        break;
                }
                case '$':
                        sb_putc(&b, geteuid() == 0 ? '#' : '$');
                        break;
                case 'n':
                        sb_putc(&b, '\n');
                        break;
                case 'e':
                        sb_putc(&b, 27);
                        break;
                case '\\':
                        sb_putc(&b, '\\');
                        break;
                case 's':
                        sb_puts(&b, "evil");
                        break;
                case 'v':
                        sb_puts(&b, "0.1");
                        break;
                case '[':
                case ']':
                        break;
                default:
                        sb_putc(&b, '\\');
                        sb_putc(&b, *p);
                        break;
                }
        }
        return sb_finish(&b);
}

static void expand_parts(expctx* e, word_part* parts);

static void apply_ops(expctx* e, pref* r, const char* inner, size_t n, word* argword,
                      word* replword, pval* v, int* at, int* star, int* emitted)
{
        shell* sh = e->sh;
        char op[3] = {0};
        size_t i = sh_param_op(inner, n, r->op_start, op);
        if (!op[0])
                return;
        r->arg_start = i;

        if (op[0] == '-' || op[0] == '+' || op[0] == '=' || op[0] == '?' ||
            (op[0] == ':' && op[1] && strchr("-=?+", op[1]))) {
                char which = op[op[1] ? 1 : 0];
                int null = pval_null(v);
                int unset = v->n == 0;
                int test = op[0] == ':' ? null : unset;
                if (which == '-' || which == '+') {
                        int use_word = (which == '-') ? test : !test;
                        if (use_word) {
                                /* splice the word into the field stream, keeping
                                 * its field structure and quote provenance */
                                int save_fdq = e->force_dq;
                                int save_oparg = e->oparg;
                                e->force_dq = e->in_dq || e->force_dq;
                                e->oparg = 1;
                                if (argword) {
                                        expand_parts(e, argword->parts);
                                        if (argword->explicit_empty)
                                                xf_mark_quoted(e->xf);
                                } else {
                                        expctx sub = *e;
                                        expand_text(&sub, inner + i, inner + n);
                                }
                                e->force_dq = save_fdq;
                                e->oparg = save_oparg;
                                pval_free(v);
                                *at = *star = 0;
                                *emitted = 1;
                                return;
                        }
                        if (which == '+')
                                pval_free(v); /* empty result */
                        return;
                }
                if (which == '=') {
                        if (test) {
                                char* w = oparg_string(e, argword, inner + i, n - i);
                                assign_named(sh, r, w);
                                pval_free(v);
                                pval_push(v, w);
                                free(w);
                                *at = *star = 0;
                        }
                } else { /* ? */
                        if (test) {
                                char* w = oparg_string(e, argword, inner + i, n - i);
                                if (*w)
                                        sh_error(sh, 1, "%s: %s", r->name, w);
                                else
                                        sh_error(sh, 1, "%s: parameter null or not set", r->name);
                                free(w);
                        }
                }
                return;
        }

        if (!strcmp(op, "#") || !strcmp(op, "##") || !strcmp(op, "%") || !strcmp(op, "%%")) {
                unsigned char* q = NULL;
                char* pat = oparg_pattern(e, argword, inner + i, n - i, &q);
                int longest = op[1] != 0;
                int is_prefix = op[0] == '#';
                for (size_t k = 0; k < v->n; k++) {
                        if (is_prefix)
                                remove_prefix(sh, &v->v[k], pat, q, longest);
                        else
                                remove_suffix(sh, &v->v[k], pat, q, longest);
                }
                free(pat);
                free(q);
                return;
        }

        if (op[0] == '/') {
                unsigned char* q = NULL;
                char* pat;
                char* repl;
                char* patraw = NULL;
                if (argword) {
                        pat = expand_pattern_word(sh, argword, &q);
                        repl = replword ? expand_word_to_string_ir(sh, replword) : xstrdup("");
                } else {
                        /* split arg into pattern/replacement at first unescaped top-level '/' */
                        size_t arglen = n - i;
                        size_t split = SIZE_MAX;
                        int depth = 0;
                        for (size_t k = 0; k < arglen; k++) {
                                char c = inner[i + k];
                                if (c == '\\' && k + 1 < arglen) {
                                        k++;
                                        continue;
                                }
                                if (c == '[') {
                                        depth++;
                                } else if (c == ']') {
                                        depth--;
                                } else if (c == '/' && depth == 0) {
                                        split = k;
                                        break;
                                }
                        }
                        const char* replraw = "";
                        if (split == SIZE_MAX) {
                                patraw = xstrndup(inner + i, arglen);
                        } else {
                                patraw = xstrndup(inner + i, split);
                                replraw = inner + i + split + 1;
                        }
                        pat = expand_pattern(sh, patraw, &q);
                        repl = expand_to_string(sh, replraw);
                }
                int global = op[1] == '/';
                int mode = 0;
                if (op[1] == '#')
                        mode = 1;
                else if (op[1] == '%')
                        mode = 2;
                for (size_t k = 0; k < v->n; k++)
                        replace_pat(sh, &v->v[k], pat, q, repl, global, mode);
                free(pat);
                free(q);
                free(repl);
                free(patraw);
                return;
        }

        if (op[0] == ':') {
                /* substring: offset[:length] */
                int colon = top_level_colon(inner, n, i);
                char* offtxt = colon < 0 ? xstrndup(inner + i, n - i) : xstrndup(inner + i, (size_t)colon - i);
                char* lentxt = colon < 0 ? NULL : xstrndup(inner + colon + 1, n - colon - 1);
                int err = 0;
                char* offexp = expand_to_string(sh, offtxt);
                intmax_t off = arith_eval(sh, offexp, &err);
                free(offexp);
                if (err)
                        sh_error(sh, 1, "arithmetic syntax error in substring offset: %s", offtxt);
                intmax_t llen = -1;
                int has_len = 0;
                if (lentxt) {
                        char* lenexp = expand_to_string(sh, lentxt);
                        llen = arith_eval(sh, lenexp, &err);
                        free(lenexp);
                        has_len = 1;
                        if (err)
                                sh_error(sh, 1, "arithmetic syntax error in substring length: %s", lentxt);
                }
                free(offtxt);
                free(lentxt);

                int positional = (!strcmp(r->name, "@") || !strcmp(r->name, "*")) && !r->has_sub;
                if (positional) {
                        /* list is $0 then params */
                        pval tmp = {0};
                        pval_push(&tmp, sh->argv0 ? sh->argv0 : "evil");
                        for (int k = 0; k < sh->argc; k++)
                                pval_push(&tmp, sh->argv[k]);
                        intmax_t len = (intmax_t)tmp.n;
                        intmax_t o = off;
                        if (o < 0)
                                o += len;
                        if (o < 0)
                                o = len; /* before the start: empty */
                        intmax_t cnt = has_len ? llen : len - o;
                        if (cnt < 0)
                                cnt = len - o + cnt;
                        if (cnt < 0)
                                cnt = 0;
                        if (o > len)
                                o = len;
                        if (o + cnt > len)
                                cnt = len - o;
                        pval_free(v);
                        for (intmax_t k = 0; k < cnt; k++)
                                pval_push(v, tmp.v[o + k]);
                        pval_free(&tmp);
                        return;
                }
                if (v->indexed) {
                        /* array: bash's array_subrange treats the offset as an
                         * INDEX, not a position in the element list */
                        if (v->n == 0)
                                return;
                        intmax_t maxidx = v->idx[v->n - 1]; /* ascending */
                        intmax_t o = off;
                        if (o < 0)
                                o += maxidx + 1;
                        if (o < 0) {
                                /* before the first index: no elements */
                                pval_free(v);
                                return;
                        }
                        size_t k0 = 0;
                        while (k0 < v->n && v->idx[k0] < o)
                                k0++;
                        intmax_t avail = (intmax_t)(v->n - k0);
                        intmax_t cnt = has_len ? llen : avail;
                        if (cnt < 0) {
                                cnt = avail + cnt;
                                if (cnt < 0)
                                        sh_error(sh, 1, "substring expression < 0");
                        }
                        pval tmp = {0};
                        for (intmax_t k = 0; k < cnt && k0 + (size_t)k < v->n; k++)
                                pval_push_idx(&tmp, v->v[k0 + (size_t)k],
                                              v->idx[k0 + (size_t)k]);
                        pval_free(v);
                        *v = tmp;
                        return;
                }
                if (*at || *star || v->n > 1) {
                        intmax_t len = (intmax_t)v->n;
                        intmax_t o = off;
                        if (o < 0)
                                o += len;
                        intmax_t cnt = has_len ? llen : len - o;
                        if (o < 0) {
                                /* offset before start: empty */
                                o = len;
                                cnt = 0;
                        } else if (cnt < 0) {
                                cnt = len - o + cnt;
                                if (cnt < 0)
                                        sh_error(sh, 1, "substring expression < 0");
                        }
                        if (o > len)
                                o = len;
                        if (o + cnt > len)
                                cnt = len - o;
                        pval tmp = {0};
                        for (intmax_t k = 0; k < cnt; k++)
                                pval_push(&tmp, v->v[o + k]);
                        pval_free(v);
                        *v = tmp;
                        return;
                }
                for (size_t k = 0; k < v->n; k++) {
                        char* s = v->v[k];
                        intmax_t len = (intmax_t)mb_str_len(s);
                        intmax_t o = off;
                        if (o < 0)
                                o += len;
                        intmax_t cnt = has_len ? llen : len - o;
                        if (o < 0) {
                                o = len;
                                cnt = 0;
                        } else if (cnt < 0) {
                                cnt = len - o + cnt;
                                if (cnt < 0)
                                        sh_error(sh, 1, "substring expression < 0");
                        }
                        if (o > len)
                                o = len;
                        if (cnt < 0)
                                cnt = 0;
                        if (o + cnt > len)
                                cnt = len - o;
                        size_t bs = mb_byte_off(s, (size_t)o);
                        size_t be = mb_byte_off(s, (size_t)(o + cnt));
                        char* ns = xstrndup(s + bs, be - bs);
                        pval_set(v, k, ns);
                }
                return;
        }

        if (op[0] == '^' || op[0] == ',') {
                int upper = op[0] == '^';
                int all = op[1] != 0;
                const char* pat = "?";
                unsigned char* q = NULL;
                char* patalloc = NULL;
                if (i < n) {
                        patalloc = oparg_pattern(e, argword, inner + i, n - i, &q);
                        pat = patalloc;
                }
                for (size_t k = 0; k < v->n; k++) {
                        const char* s = v->v[k];
                        strbuf out;
                        sb_init(&out);
                        const char* p = s;
                        while (*p) {
                                size_t adv = mb_char_bytes(p);
                                char* one = xstrndup(p, adv);
                                int m = q ? pattern_match(sh, pat, q, one) : 1;
                                free(one);
                                if (m) {
                                        size_t used = 0;
                                        char* conv = mb_convert_char(p, &used, upper);
                                        sb_puts(&out, conv);
                                        free(conv);
                                        p += used;
                                } else {
                                        sb_putn(&out, p, adv);
                                        p += adv;
                                }
                                if (!all)
                                        break;
                        }
                        if (!all)
                                sb_puts(&out, p);
                        pval_set(v, k, sb_finish(&out));
                }
                free(q);
                free(patalloc);
                return;
        }

        if (op[0] == '@') {
                if (op[1] == 'a' || op[1] == 'A' || op[1] == 'K' || op[1] == 'P') {
                        var* vv = var_find(sh->scope, r->name);
                        char* res;
                        if (op[1] == 'P')
                                res = prompt_expand(sh, vv && vv->value ? vv->value : "");
                        else if (op[1] == 'a')
                                res = vv ? attr_letters(vv) : xstrdup("");
                        else if (op[1] == 'A')
                                res = param_declaration(r->name, vv);
                        else
                                res = param_kv(vv);
                        pval_free(v);
                        pval_push_owned(v, res);
                        return;
                }
                for (size_t k = 0; k < v->n; k++) {
                        char* s = v->v[k];
                        char* ns = NULL;
                        switch (op[1]) {
                        case 'Q': {
                                int ctrl = 0;
                                for (const char* sp = s; *sp; sp++)
                                        if ((unsigned char)*sp < 0x20 || *sp == 0x7f) {
                                                ctrl = 1;
                                                break;
                                        }
                                if (ctrl) {
                                        ns = ansi_c_quote(s);
                                        break;
                                }
                                /* bash @Q always single-quotes */
                                strbuf qb;
                                sb_init(&qb);
                                sb_putc(&qb, '\'');
                                for (const char* sp = s; *sp; sp++) {
                                        if (*sp == '\'')
                                                sb_puts(&qb, "'\\''");
                                        else
                                                sb_putc(&qb, *sp);
                                }
                                sb_putc(&qb, '\'');
                                ns = sb_finish(&qb);
                                break;
                        }
                        case 'E':
                                ns = decode_escapes(s);
                                break;
                        case 'U':
                                ns = case_convert_str(s, 1, 1);
                                break;
                        case 'u':
                                ns = case_convert_str(s, 1, 0);
                                break;
                        case 'L':
                                ns = case_convert_str(s, 0, 1);
                                break;
                        default:
                                ns = xstrdup(s);
                                break;
                        }
                        pval_set(v, k, ns);
                }
                return;
        }
}

static void expand_param(expctx* e, const char* inner, size_t n, int terminated)
{
        shell* sh = e->sh;
        if (!terminated)
                sh_error(sh, 2, "bad substitution: `${%s'", inner);
        pref r;
        sh_param_parse(inner, n, &r);
        if (n == 0)
                sh_error(sh, 1, "bad substitution: ${}");
        if (!r.name[0])
                sh_error(sh, 1, "bad substitution: ${%s}", inner);
        if (r.length && r.op_start < n) {
                char opx[3];
                sh_param_op(inner, n, r.op_start, opx);
                if (opx[0])
                        sh_error(sh, 1, "bad substitution: ${%s}", inner);
        }
        int at = 0, star = 0;
        char* indirect_name = NULL;

        if (r.indirect) {
                if (r.has_sub && (!strcmp(r.sub, "@") || !strcmp(r.sub, "*"))) {
                        var* v = var_find(sh->scope, r.name);
                        pval keys = {0};
                        if (v) {
                                if (v->attrs & V_ASSOC) {
                                        for (size_t k = 0; k < v->assoc_len; k++)
                                                pval_push(&keys, v->assoc[k].key);
                                } else if (v->attrs & V_ARRAY) {
                                        var_array_iter it;
                                        intmax_t ai;
                                        char* av;
                                        var_array_iter_init(&it, v);
                                        while (var_array_iter_next(&it, &ai, &av)) {
                                                char buf[32];
                                                snprintf(buf, sizeof(buf), "%jd", ai);
                                                pval_push_idx(&keys, buf, ai);
                                        }
                                } else if (v->value) {
                                        /* scalar counts as a one-element array */
                                        pval_push(&keys, "0");
                                }
                        }
                        at = !strcmp(r.sub, "@");
                        star = !at;
                        append_pval(e, &keys, at, star);
                        pval_free(&keys);
                        return;
                }
                if (!r.has_sub && r.op_start < n && (inner[r.op_start] == '@' || inner[r.op_start] == '*') &&
                    r.op_start + 1 == n) {
                        pval names = {0};
                        collect_prefix_names(sh, r.name, &names);
                        at = inner[r.op_start] == '@';
                        star = !at;
                        append_pval(e, &names, at, star);
                        pval_free(&names);
                        return;
                }
                /* ${!ref} on a nameref yields the final referenced name */
                var* rawv = var_find_raw(sh->scope, r.name);
                if (rawv && (rawv->attrs & V_NAMEREF) && !r.has_sub) {
                        const char* nm = rawv->value ? rawv->value : "";
                        var* cur = rawv;
                        int guard = 0;
                        while (cur && (cur->attrs & V_NAMEREF) && cur->value && guard++ < 16) {
                                nm = cur->value;
                                char* base = xstrdup(nm);
                                char* br = strchr(base, '[');
                                if (br) {
                                        char* rb = strrchr(br, ']');
                                        if (rb) {
                                                *rb = 0;
                                                *br = 0;
                                        }
                                }
                                cur = var_find_raw(sh->scope, base);
                                free(base);
                        }
                        pval nv = {0};
                        pval_push(&nv, nm);
                        append_pval(e, &nv, 0, 0);
                        pval_free(&nv);
                        return;
                }
                /* indirect: value of name is the real name */
                int a0, s0;
                pval tmp = get_named(sh, r.name, r.has_sub ? r.sub : NULL, &a0, &s0);
                if (tmp.n > 0 && tmp.v[0][0])
                        indirect_name = xstrdup(tmp.v[0]);
                pval_free(&tmp);
                /* the inner subscript was consumed by the indirection */
                r.has_sub = 0;
                r.sub[0] = 0;
                if (!indirect_name) {
                        /* unset target: a command error (bash) */
                        sh_cmd_error(sh, 1, "%s: invalid indirect expansion", r.name);
                }
                /* ${!ref} where the value is name[sub] */
                if (!r.has_sub) {
                        char* br = strchr(indirect_name, '[');
                        char* rb = br ? strrchr(br, ']') : NULL;
                        if (br && rb) {
                                *rb = 0;
                                snprintf(r.sub, sizeof(r.sub), "%s", br + 1);
                                *br = 0;
                                r.has_sub = 1;
                        }
                }
                /* a name with spaces, slashes, ... is an error (bash) */
                if (strspn(indirect_name,
                           "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
                           "0123456789_@*#?$!") != strlen(indirect_name))
                        sh_cmd_error(sh, 1, "%s: invalid variable name", indirect_name);
        }

        const char* name = indirect_name ? indirect_name : r.name;
        pval v = get_named(sh, name, r.has_sub ? r.sub : NULL, &at, &star);
        check_nounset(e, name, inner, n, r.op_start, &v, at, star);

        if (r.length) {
                char* s;
                if (at || star)
                        s = itoa_s((intmax_t)v.n);
                else
                        s = itoa_s((intmax_t)mb_str_len(v.n ? v.v[0] : ""));
                xf_puts(e->xf, s, e->in_dq);
                if (e->in_dq)
                        xf_mark_quoted(e->xf);
                free(s);
                pval_free(&v);
                free(indirect_name);
                return;
        }

        /* operators need the original name for assignment side effects */
        char save_name[sizeof(r.name)];
        memcpy(save_name, r.name, sizeof(r.name));
        if (indirect_name)
                snprintf(r.name, sizeof(r.name), "%s", indirect_name);

        int emitted = 0;
        apply_ops(e, &r, inner, n, NULL, NULL, &v, &at, &star, &emitted);
        if (!emitted)
                append_pval(e, &v, at, star);
        pval_free(&v);
        free(indirect_name);
}

/* expand a compiled ${...} part: the argument word comes from the IR */
/* set -u: error on unset parameter unless an operator supplies a default */
static void check_nounset(expctx* e, const char* name, const char* inner, size_t n,
                          size_t op_start, pval* v, int at, int star)
{
        if (!e->sh->opt_nounset || v->n > 0 || at || star)
                return;
        char op[3] = {0};
        if (inner)
                sh_param_op(inner, n, op_start, op);
        if (op[0] == '-' || op[0] == '=' || op[0] == '+' || (op[0] == ':' && op[1]))
                return;
        sh_error(e->sh, 127, "%s: unbound variable", name);
}

static void expand_param_part(expctx* e, word_part* part)
{
        if (part->u.param.len == 0)
                sh_error(e->sh, 1, "bad substitution: ${}");
        if (!part->u.param.name || !part->u.param.name[0])
                sh_error(e->sh, 1, "bad substitution: ${%s}", part->u.param.text);
        if (part->u.param.length || part->u.param.indirect) {
                /* length/indirect logic lives in the text path */
                expand_param(e, part->u.param.text, part->u.param.len, 1);
                return;
        }
        pref r;
        memset(&r, 0, sizeof(r));
        if (part->u.param.name)
                snprintf(r.name, sizeof(r.name), "%s", part->u.param.name);
        if (part->u.param.sub) {
                snprintf(r.sub, sizeof(r.sub), "%s", part->u.param.sub);
                r.has_sub = 1;
        }
        r.op_start = part->u.param.op_start;
        r.arg_start = part->u.param.arg_start;

        int at = 0, star = 0;
        pval v = get_named(e->sh, r.name, r.has_sub ? r.sub : NULL, &at, &star);
        check_nounset(e, r.name, part->u.param.text, part->u.param.len, r.op_start, &v, at, star);
        int emitted = 0;
        apply_ops(e, &r, part->u.param.text, part->u.param.len, part->u.param.argword,
                  part->u.param.replword, &v, &at, &star, &emitted);
        if (!emitted)
                append_pval(e, &v, at, star);
        pval_free(&v);
}

/* ================= dollar expansions ================= */

/* $(<file) reads the file without forking a subshell (bash optimization).
 * Returns NULL if the text is not a pure input redirection. */
static char* try_read_file_subst(shell* sh, const char* text)
{
        const char* p = text;
        while (*p == ' ' || *p == '\t' || *p == '\n')
                p++;
        while (isdigit((unsigned char)*p))
                p++;
        if (*p != '<')
                return NULL;
        p++;
        while (*p == ' ' || *p == '\t' || *p == '\n')
                p++;
        const char* end = p + strlen(p);
        while (end > p && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\n'))
                end--;
        if (end == p)
                return NULL;
        for (const char* t = p; t < end; t++) {
                char c = *t;
                if (c == '\\' && t + 1 < end) {
                        t++;
                        continue;
                }
                if (c == '\'' || c == '"') {
                        const char* r = (c == '\'') ? scan_skip_sq(t, end) : scan_skip_dq(t, end);
                        t = r - 1;
                        continue;
                }
                if ((c == '<' || c == '>') && t + 1 < end && t[1] == '(') {
                        /* process substitution is a valid redirect target */
                        t = scan_skip_group(t + 2, end, '(', ')') - 1;
                        continue;
                }
                if (c == ' ' || c == '\t' || c == '\n' || c == ';' || c == '|' || c == '&' ||
                    c == '>' || c == '<' || c == '(' || c == ')')
                        return NULL;
        }
        char* raw = xstrndup(p, (size_t)(end - p));
        strvec v;
        sv_init(&v);
        expand_word(sh, raw, XF_TILDE, &v);
        free(raw);
        if (v.len != 1) {
                sv_free(&v);
                return NULL;
        }
        int fd = open(v.v[0], O_RDONLY);
        sv_free(&v);
        if (fd < 0) {
                sh->subst_status = 1;
                return xstrdup("");
        }
        strbuf b;
        sb_init(&b);
        char buf[4096];
        for (;;) {
                ssize_t n = read(fd, buf, sizeof(buf));
                if (n < 0 && errno == EINTR)
                        continue;
                if (n <= 0)
                        break;
                sb_putn(&b, buf, (size_t)n);
        }
        close(fd);
        char* r = sb_finish(&b);
        size_t len = strlen(r);
        while (len && r[len - 1] == '\n')
                r[--len] = 0;
        return r;
}

static void expand_arith_part(expctx* e, const char* text, size_t len)
{
        shell* sh = e->sh;
        char* raw = xstrndup(text, len);
        char* exp = expand_to_string(sh, raw);
        free(raw);
        int err = 0;
        intmax_t val = arith_eval(sh, exp, &err);
        if (err == 3)
                sh_error(sh, 1, "attempted assignment to non-variable: %s", exp);
        if (err == 4) { /* readonly: message already printed */
                free(exp);
                sh_throw(sh, EXN_ARITH, 1, 0);
        }
        if (err)
                sh_arith_error(sh, "%s: %s", err == 2 ? "division by 0" : "arithmetic syntax error", exp);
        free(exp);
        char* s = itoa_s(val);
        xf_puts(e->xf, s, e->in_dq);
        if (e->in_dq)
                xf_mark_quoted(e->xf);
        free(s);
}

static const char* expand_dollar(expctx* e, const char* p, const char* end)
{
        shell* sh = e->sh;
        if (p + 1 >= end) {
                xf_putc(e->xf, '$', e->in_dq);
                return p + 1;
        }
        char n = p[1];

        if (n == '[') {
                /* $[expr]: the old arithmetic expansion syntax */
                const char* close = scan_skip_group(p + 2, end, '[', ']');
                if (close == end && end[-1] != ']') {
                        xf_putc(e->xf, '$', e->in_dq);
                        return p + 1;
                }
                expand_arith_part(e, p + 2, (size_t)(close - p - 3));
                return close;
        }
        if (n == '(') {
                if (p + 2 < end && p[2] == '(') {
                        const char* close = scan_dparen_end(p + 3, end);
                        if (!close) {
                                xf_putc(e->xf, '$', e->in_dq);
                                return p + 1;
                        }
                        expand_arith_part(e, p + 3, (size_t)(close - p - 3));
                        return close + 2;
                }
                const char* close = scan_skip_group(p + 2, end, '(', ')');
                size_t tlen = close > p + 2 ? (size_t)(close - p - 3) : 0;
                char* text = xstrndup(p + 2, tlen);
                char* fast = try_read_file_subst(sh, text);
                char* res = fast ? fast : (sh->cmdsub ? sh->cmdsub(sh, text) : xstrdup(""));
                free(text);
                xf_puts(e->xf, res, e->in_dq);
                if (e->in_dq)
                        xf_mark_quoted(e->xf);
                free(res);
                return close;
        }
        if (n == '{') {
                const char* close = p + 2;
                /* find matching } */
                int depth = 0;
                while (close < end) {
                        if (*close == '\\' && close + 1 < end) {
                                close += 2;
                                continue;
                        }
                        if (*close == '\'' || *close == '"') {
                                const char* q = (*close == '\'') ? scan_skip_sq(close, end) : scan_skip_dq(close, end);
                                close = q;
                                continue;
                        }
                        if (*close == '$' && close + 1 < end && (*close == '{' || *close == '(')) {
                                close = scan_skip_dollar(close, end);
                                continue;
                        }
                        if (*close == '{')
                                depth++;
                        else if (*close == '}') {
                                if (depth == 0)
                                        break;
                                depth--;
                        }
                        close++;
                }
                int terminated = close < end;
                if (terminated && p + 2 < end && funsub_char((unsigned char)p[2])) {
                        /* ${ command; }: command substitution */
                        size_t ioff = p[2] == '|' ? 3 : 2;
                        char* text = xstrndup(p + ioff, (size_t)(close - (p + ioff)));
                        char* res = sh->cmdsub ? sh->cmdsub(sh, text) : xstrdup("");
                        free(text);
                        xf_puts(e->xf, res, e->in_dq);
                        if (e->in_dq)
                                xf_mark_quoted(e->xf);
                        free(res);
                        return close + 1;
                }
                char* inner = xstrndup(p + 2, (size_t)(close - p - 2));
                expand_param(e, inner, strlen(inner), terminated);
                free(inner);
                return terminated ? close + 1 : close;
        }
        if (n == '\'' && !e->in_dq) {
                const char* q;
                char* s = ansi_c_decode(p + 2, end, &q);
                xf_puts(e->xf, s, 1);
                xf_mark_quoted(e->xf);
                free(s);
                return q;
        }
        if (n == '"' && !e->in_dq) {
                const char* q = scan_skip_dq(p + 1, end);
                const char* ce = (q > p + 2 && q <= end && q[-1] == '"') ? q - 1 : q;
                expctx sub = *e;
                sub.in_dq = 1;
                expand_text(&sub, p + 2, ce);
                if (ce == p + 2)
                        xf_mark_quoted(e->xf);
                return q;
        }
        if (n == '#' || n == '?' || n == '$' || n == '!' || n == '-' || n == '*' || n == '@') {
                char name[2] = {n, 0};
                int at = 0, star = 0;
                pval v = get_named(sh, name, NULL, &at, &star);
                append_pval(e, &v, at, star);
                pval_free(&v);
                return p + 2;
        }
        if (isdigit((unsigned char)n)) {
                char name[2] = {n, 0};
                int at = 0, star = 0;
                pval v = get_named(sh, name, NULL, &at, &star);
                append_pval(e, &v, at, star);
                pval_free(&v);
                return p + 2;
        }
        if (isalpha((unsigned char)n) || n == '_') {
                const char* q = p + 1;
                while (q < end && (isalnum((unsigned char)*q) || *q == '_'))
                        q++;
                char* name = xstrndup(p + 1, (size_t)(q - p - 1));
                int at = 0, star = 0;
                pval v = get_named(sh, name, NULL, &at, &star);
                check_nounset(e, name, NULL, 0, 0, &v, at, star);
                append_pval(e, &v, at, star);
                pval_free(&v);
                free(name);
                return q;
        }
        xf_putc(e->xf, '$', e->in_dq);
        return p + 1;
}

/* backtick command substitution */
static const char* expand_backtick(expctx* e, const char* p, const char* end)
{
        const char* q = scan_skip_bt(p, end);
        const char* ce = (q > p + 1 && q <= end && q[-1] == '`') ? q - 1 : q;
        strbuf b;
        sb_init(&b);
        for (const char* t = p + 1; t < ce; t++) {
                if (*t == '\\' && t + 1 < ce && (t[1] == '$' || t[1] == '`' || t[1] == '\\')) {
                        sb_putc(&b, t[1]);
                        t++;
                } else {
                        sb_putc(&b, *t);
                }
        }
        char* text = sb_finish(&b);
        char* res = e->sh->cmdsub ? e->sh->cmdsub(e->sh, text) : xstrdup("");
        free(text);
        xf_puts(e->xf, res, e->in_dq);
        if (e->in_dq)
                xf_mark_quoted(e->xf);
        free(res);
        return q;
}

static int try_tilde(expctx* e, const char** pp, const char* end)
{
        const char* p = *pp;
        const char* q = p + 1;
        while (q < end && *q != '/' && *q != ':')
                q++;
        char* user = xstrndup(p + 1, (size_t)(q - p - 1));
        const char* home = NULL;
        if (!*user)
                home = var_get_str(e->sh->scope, "HOME");
        else if (!strcmp(user, "+"))
                home = var_get_str(e->sh->scope, "PWD");
        else if (!strcmp(user, "-"))
                home = var_get_str(e->sh->scope, "OLDPWD");
        else {
                struct passwd* pw = getpwnam(user);
                if (pw)
                        home = pw->pw_dir;
        }
        free(user);
        if (!home)
                return 0;
        xf_puts(e->xf, home, 1);
        *pp = q;
        return 1;
}

static void expand_text(expctx* e, const char* p, const char* end)
{
        if (e->depth > 64) {
                sh_error(e->sh, 1, "expression recursion level exceeded");
                return;
        }
        while (p < end) {
                char c = *p;
                if (c == '\\') {
                        if (p + 1 >= end) {
                                xf_putc(e->xf, '\\', e->in_dq);
                                p++;
                                continue;
                        }
                        char n = p[1];
                        if (n == '\n') {
                                p += 2;
                                continue;
                        }
                        if (e->in_dq) {
                                if (n == '$' || n == '`' || n == '"' || n == '\\') {
                                        xf_putc(e->xf, n, 1);
                                        p += 2;
                                } else {
                                        xf_putc(e->xf, '\\', 1);
                                        p++;
                                }
                        } else {
                                xf_putc(e->xf, n, 1);
                                p += 2;
                        }
                        e->tilde_next = 0;
                        continue;
                }
                if (!e->in_dq && c == '\'') {
                        const char* q = scan_skip_sq(p, end);
                        const char* ce = (q > p + 1 && q <= end && q[-1] == '\'') ? q - 1 : q;
                        for (const char* t = p + 1; t < ce; t++)
                                xf_putc(e->xf, *t, 1);
                        xf_mark_quoted(e->xf);
                        p = q;
                        e->tilde_next = 0;
                        continue;
                }
                if (c == '"') {
                        const char* q = scan_skip_dq(p, end);
                        const char* ce = (q > p + 1 && q <= end && q[-1] == '"') ? q - 1 : q;
                        expctx sub = *e;
                        sub.in_dq = 1;
                        sub.depth = e->depth + 1;
                        expand_text(&sub, p + 1, ce);
                        if (ce == p + 1)
                                xf_mark_quoted(e->xf);
                        p = q;
                        e->tilde_next = 0;
                        continue;
                }
                if (c == '`') {
                        p = expand_backtick(e, p, end);
                        e->tilde_next = 0;
                        continue;
                }
                if (c == '$') {
                        p = expand_dollar(e, p, end);
                        e->tilde_next = 0;
                        continue;
                }
                if (!e->in_dq && !e->no_procsub && (c == '<' || c == '>') && p + 1 < end && p[1] == '(') {
                        const char* q = scan_skip_group(p + 2, end, '(', ')');
                        size_t tlen = q > p + 2 ? (size_t)(q - p - 3) : 0;
                        char* text = xstrndup(p + 2, tlen);
                        int rfd = -1, wfd = -1;
                        int fds[2];
                        if (pipe(fds) == 0) {
                                if (c == '<') {
                                        rfd = fds[0];
                                        wfd = fds[1];
                                } else {
                                        rfd = fds[1];
                                        wfd = fds[0];
                                }
                                /* for <(...): child writes to pipe write end; parent reads
                                 * for >(...): child reads from pipe read end; parent writes */
                                int child_out = (c == '<') ? fds[1] : -1;
                                int child_in = (c == '>') ? fds[0] : -1;
                                if (e->sh->spawn_text)
                                        e->sh->spawn_text(e->sh, text, child_in, child_out);
                                if (c == '<')
                                        close(fds[1]);
                                else
                                        close(fds[0]);
                                register_procsub_fd(e->sh, c == '<' ? fds[0] : fds[1]);
                        }
                        char buf[64];
                        snprintf(buf, sizeof(buf), "/dev/fd/%d", c == '<' ? rfd : wfd);
                        xf_puts(e->xf, buf, 1);
                        free(text);
                        p = q;
                        e->tilde_next = 0;
                        continue;
                }
                if (!e->in_dq && c == '~' && e->tilde_next) {
                        if (try_tilde(e, &p, end)) {
                                e->tilde_next = 0;
                                continue;
                        }
                }
                /* 2 = literal source text: glob-active but never split */
                xf_putc(e->xf, c,
                        (e->in_dq || e->force_dq) ? 1 : (e->oparg ? 0 : 2));
                if (e->assign_mode && (c == ':' || c == '='))
                        e->tilde_next = 1;
                else
                        e->tilde_next = 0;
                p++;
        }
}

/* ================= splitting / globbing ================= */

static int ifs_is_ws(char c)
{
        return c == ' ' || c == '\t' || c == '\n';
}

static void split_one(shell* sh, xfield* f, xfields* out)
{
        const char* s = f->s;
        size_t len = f->len;
        const char* ifs = shell_ifs(sh);
        size_t start = 0;
        int ifsp = 0;
        int emitted = 0;

        /* no unquoted separator: the field itself is the result (move it) */
        size_t sep = len;
        for (size_t i = 0; i < len; i++) {
                if (f->q[i] == 0 && s[i] && strchr(ifs, s[i])) {
                        sep = i;
                        break;
                }
        }
        if (sep == len) {
                if (len == 0 && !f->has_quoted)
                        return;
                xf_new_field(out);
                out->v[out->len - 1] = *f;
                memset(f, 0, sizeof(*f));
                return;
        }

        for (size_t i = 0; i < len; i++) {
                if (f->q[i] || !s[i] || !strchr(ifs, s[i]))
                        continue;
                char c = s[i];
                if (ifs_is_ws(c)) {
                        if (i > start) {
                                xf_new_field(out);
                                xf_putn(out, s + start, f->q + start, i - start);
                                emitted = 1;
                        }
                        start = i + 1;
                        ifsp = 1;
                } else {
                        if (!ifsp) {
                                xf_new_field(out);
                                xf_putn(out, s + start, f->q + start, i - start);
                                emitted = 1;
                        }
                        start = i + 1;
                        ifsp = 0;
                }
        }
        if (start < len) {
                xf_new_field(out);
                xf_putn(out, s + start, f->q + start, len - start);
                emitted = 1;
        }
        if (!emitted && len == 0 && f->has_quoted) {
                xf_new_field(out);
                xf_mark_quoted(out);
        }
}

static int has_glob_chars(xfield* f)
{
        for (size_t i = 0; i < f->len; i++) {
                if (f->q[i] == 1)
                        continue;
                if (f->s[i] == '*' || f->s[i] == '?' || f->s[i] == '[')
                        return 1;
        }
        return 0;
}

static char* field_literal(xfield* f)
{
        return xstrndup(f->s ? f->s : "", f->len);
}

static char* make_glob_pattern(xfield* f)
{
        strbuf b;
        sb_init(&b);
        for (size_t i = 0; i < f->len; i++) {
                char c = f->s[i];
                if (f->q[i] == 1) {
                        if (c == '\\' || c == '*' || c == '?' || c == '[' || c == ']')
                                sb_putc(&b, '\\');
                        sb_putc(&b, c);
                } else {
                        sb_putc(&b, c);
                }
        }
        return sb_finish(&b);
}

static int cmp_str(const void* a, const void* b)
{
        return strcmp(*(char* const*)a, *(char* const*)b);
}

static int field_has_extglob(const xfield* f)
{
        for (size_t i = 0; i + 1 < f->len; i++)
                if (f->q[i] != 1 && strchr("?*+@!", f->s[i]) && f->q[i + 1] != 1 &&
                    f->s[i + 1] == '(')
                        return 1;
        return 0;
}

/* recursive pathname expansion with our own pattern matcher (extglob) */
static void glob_walk(shell* sh, const char* pat, const unsigned char* q,
                      const char* dir, strvec* out, int depth);

/* GLOBIGNORE: colon-separated pattern list. Setting it (even to an empty
 * value) also turns on dot matching, like bash. */
static int globignore_set(shell* sh)
{
        return var_find(sh->scope, "GLOBIGNORE") != NULL;
}

static int globignore_match(shell* sh, const char* name, const char* gi)
{
        int flags = FNM_PATHNAME;
#ifdef FNM_EXTMATCH
        flags |= FNM_EXTMATCH;
#endif
#ifdef FNM_CASEFOLD
        if (sh->shopt_nocaseglob)
                flags |= FNM_CASEFOLD;
#endif
        while (*gi) {
                const char* p = gi;
                int depth = 0, bracket = 0;
                while (*p) {
                        if (*p == '\\' && p[1]) {
                                p += 2;
                                continue;
                        }
                        if (*p == '[') {
                                bracket = 1;
                        } else if (*p == ']') {
                                bracket = 0;
                        } else if (!bracket && !depth && *p == ':') {
                                break;
                        } else if (!bracket && depth == 0 &&
                                   (*p == '@' || *p == '?' || *p == '*' || *p == '+' ||
                                    *p == '!') &&
                                   p[1] == '(') {
                                depth++;
                        } else if (!bracket && *p == ')' && depth) {
                                depth--;
                        }
                        p++;
                }
                if (p > gi) {
                        char* pat = xstrndup(gi, (size_t)(p - gi));
                        int m = fnmatch(pat, name, flags) == 0;
                        free(pat);
                        if (m)
                                return 1;
                }
                if (!*p)
                        break;
                gi = p + 1;
        }
        return 0;
}

/* 0 = drop this match */
static int globignore_ok(shell* sh, const char* name, const char* gi)
{
        const char* slash = strrchr(name, '/');
        const char* base = (slash && slash[1]) ? slash + 1 : name;
        if (base[0] == '.' && (base[1] == 0 || (base[1] == '.' && base[2] == 0)))
                return 0;
        return !globignore_match(sh, name, gi);
}

/* drop ignored matches in out[from..] */
static void globignore_filter(shell* sh, strvec* out, size_t from)
{
        const char* gi = var_get_str(sh->scope, "GLOBIGNORE");
        if (!gi || !*gi)
                return;
        size_t w = from;
        for (size_t i = from; i < out->len; i++) {
                if (globignore_ok(sh, out->v[i], gi))
                        out->v[w++] = out->v[i];
                else
                        free(out->v[i]);
        }
        out->len = w;
        if (out->v)
                out->v[w] = NULL;
}

static int glob_dir_entry_ok(shell* sh, const char* nm)
{
        if (!strcmp(nm, ".") || !strcmp(nm, ".."))
                return 0;
        if (nm[0] == '.' && !sh->shopt_dotglob && !globignore_set(sh))
                return 0;
        return 1;
}

/* path in DIR for entry NM ("/x" for the root) */
static char* glob_join(const char* dir, const char* nm, int slash)
{
        strbuf b;
        sb_init(&b);
        if (!*dir)
                sb_printf(&b, "%s%s", nm, slash ? "/" : "");
        else if (!strcmp(dir, "/"))
                sb_printf(&b, "/%s%s", nm, slash ? "/" : "");
        else
                sb_printf(&b, "%s/%s%s", dir, nm, slash ? "/" : "");
        return sb_finish(&b);
}

/* recurse into real (non-symlink) directories */
static int glob_recurse_ok(const char* path)
{
        struct stat st;
        if (lstat(path, &st) != 0 || S_ISLNK(st.st_mode))
                return 0;
        return S_ISDIR(st.st_mode);
}

/* ** as the last component: DIR itself (as DIR/) and everything below */
static void globstar_all(shell* sh, const char* dir, strvec* out, int depth, int include_self)
{
        if (depth > 32)
                return;
        if (include_self && *dir) {
                strbuf b;
                sb_init(&b);
                if (!strcmp(dir, "/"))
                        sb_puts(&b, "/");
                else
                        sb_printf(&b, "%s/", dir);
                sv_push_owned(out, sb_finish(&b));
        }
        DIR* d = opendir(*dir ? dir : ".");
        if (!d)
                return;
        struct dirent* de;
        while ((de = readdir(d))) {
                if (!glob_dir_entry_ok(sh, de->d_name))
                        continue;
                char* full = glob_join(dir, de->d_name, 0);
                sv_push(out, xstrdup(full));
                if (glob_recurse_ok(full))
                        globstar_all(sh, full, out, depth + 1, 0);
                free(full);
        }
        closedir(d);
}

/* ** followed by more pattern: try the rest here and in every subdir */
static void globstar_walk(shell* sh, const char* dir, const char* rest,
                          const unsigned char* rq, strvec* out, int depth)
{
        if (depth > 32)
                return;
        glob_walk(sh, rest, rq, dir, out, depth + 1);
        DIR* d = opendir(*dir ? dir : ".");
        if (!d)
                return;
        struct dirent* de;
        while ((de = readdir(d))) {
                if (!glob_dir_entry_ok(sh, de->d_name))
                        continue;
                char* full = glob_join(dir, de->d_name, 0);
                if (glob_recurse_ok(full))
                        globstar_walk(sh, full, rest, rq, out, depth + 1);
                free(full);
        }
        closedir(d);
}

/* recursive ** with a trailing slash: every directory below DIR */
static void globstar_dirs(shell* sh, const char* dir, strvec* out, int depth)
{
        if (depth > 32)
                return;
        DIR* d = opendir(*dir ? dir : ".");
        if (!d)
                return;
        struct dirent* de;
        while ((de = readdir(d))) {
                if (!glob_dir_entry_ok(sh, de->d_name))
                        continue;
                char* full = glob_join(dir, de->d_name, 0);
                struct stat st;
                /* symlinked directories are listed but not entered */
                if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)) {
                        char* sl = glob_join(dir, de->d_name, 1);
                        sv_push_owned(out, sl);
                        if (glob_recurse_ok(full))
                                globstar_dirs(sh, full, out, depth + 1);
                }
                free(full);
        }
        closedir(d);
}

static void glob_walk(shell* sh, const char* pat, const unsigned char* q, const char* dir,
                      strvec* out, int depth)
{
        if (!pat || depth > 32)
                return;
        const char* slash = strchr(pat, '/');
        size_t clen = slash ? (size_t)(slash - pat) : strlen(pat);
        if (clen == 0) {
                if (slash)
                        glob_walk(sh, slash + 1, q + 1, "/", out, depth + 1);
                return;
        }
        if (clen == 2 && sh->shopt_globstar && !strncmp(pat, "**", 2)) {
                /* recursive ** component */
                if (!slash) {
                        globstar_all(sh, dir, out, depth, 1);
                } else if (slash[1] == 0) {
                        globstar_dirs(sh, dir, out, depth);
                } else {
                        globstar_walk(sh, dir, slash + 1, q + clen + 1, out, depth);
                }
                return;
        }
        const char* rest = slash ? slash + 1 : NULL;
        char* comp = xstrndup(pat, clen);
        unsigned char* cq = xmalloc(clen + 1);
        memcpy(cq, q, clen);
        cq[clen] = 0;

        DIR* d = opendir(*dir ? dir : ".");
        if (!d) {
                free(comp);
                free(cq);
                return;
        }
        struct dirent* de;
        while ((de = readdir(d))) {
                const char* nm = de->d_name;
                if (!strcmp(nm, ".") || !strcmp(nm, "..")) {
                        /* . and .. match only patterns that can begin with a
                         * literal dot, and never with globskipdots (bash) */
                        int allow = !sh->shopt_globskipdots &&
                                    (comp[0] == '.' ||
                                     (strchr("?*+@!", comp[0]) && strchr(comp, '.')));
                        if (!allow)
                                continue;
                } else if (nm[0] == '.' && comp[0] != '.' && !sh->shopt_dotglob &&
                           !globignore_set(sh)) {
                        continue;
                }
                /* nocaseglob only affects components with pattern magic:
                 * literal components are used verbatim (bash/glibc) */
                int magic = strpbrk(comp, "*?[") != NULL;
                if (sh->shopt_extglob && !magic)
                        for (const char* mp = comp; *mp; mp++)
                                if (strchr("@+!?", *mp) && mp[1] == '(') {
                                        magic = 1;
                                        break;
                                }
                int m;
                if (sh->shopt_nocaseglob && magic) {
                        char* lc = xstrdup(comp);
                        char* ln = xstrdup(nm);
                        for (char* z = lc; *z; z++)
                                *z = (char)tolower((unsigned char)*z);
                        for (char* z = ln; *z; z++)
                                *z = (char)tolower((unsigned char)*z);
                        m = sh->shopt_extglob ? sh_match_extglob(lc, cq, ln)
                                              : sh_match(lc, cq, ln);
                        free(lc);
                        free(ln);
                } else {
                        m = sh->shopt_extglob ? sh_match_extglob(comp, cq, nm)
                                              : sh_match(comp, cq, nm);
                }
                if (!m)
                        continue;
                strbuf pb;
                sb_init(&pb);
                if (!*dir)
                        sb_puts(&pb, nm);
                else if (!strcmp(dir, "/"))
                        sb_printf(&pb, "/%s", nm);
                else
                        sb_printf(&pb, "%s/%s", dir, nm);
                char* full = sb_finish(&pb);
                if (rest) {
                        struct stat st;
                        if (stat(full, &st) == 0 && S_ISDIR(st.st_mode))
                                glob_walk(sh, rest, q + clen + 1, full, out, depth + 1);
                        free(full);
                } else {
                        sv_push_owned(out, full);
                }
        }
        closedir(d);
        free(comp);
        free(cq);
}

static void glob_failed(shell* sh, const char* pat, xfield* f, strvec* out)
{
        if (sh->shopt_failglob) {
                warnx_("no match: %s", pat);
                sh->last_status = 1;
                sh->expand_failed = 1;
        } else if (sh->shopt_nullglob) {
                /* nothing */
        } else {
                sv_push_owned(out, field_literal(f));
        }
}

static void glob_field(shell* sh, xfield* f, strvec* out)
{
        if (sh->opt_noglob) {
                sv_push_owned(out, field_literal(f));
                return;
        }
        if (f->len == 0) {
                /* an empty field is not a pattern (e.g. "$empty") */
                sv_push_owned(out, field_literal(f));
                return;
        }
        if ((sh->shopt_extglob && field_has_extglob(f)) || sh->shopt_nocaseglob ||
            sh->shopt_globstar) {
                /* the walker only knows 0/1: literal source text is
                 * glob-active, i.e. unquoted */
                for (size_t i = 0; i < f->len; i++)
                        if (f->q[i] == 2)
                                f->q[i] = 0;
                strvec res;
                sv_init(&res);
                glob_walk(sh, f->s, f->q, "", &res, 0);
                if (res.len)
                        qsort(res.v, res.len, sizeof(char*), cmp_str);
                globignore_filter(sh, &res, 0);
                if (res.len == 0) {
                        char* lit = field_literal(f);
                        glob_failed(sh, lit, f, out);
                        free(lit);
                        free(res.v);
                } else {
                        for (size_t i = 0; i < res.len; i++)
                                sv_push_owned(out, res.v[i]);
                        free(res.v);
                }
                return;
        }
        if (!has_glob_chars(f)) {
                sv_push_owned(out, field_literal(f));
                return;
        }
        char* pat = make_glob_pattern(f);
        glob_t g;
        memset(&g, 0, sizeof(g));
        int flags = 0;
        if (sh->shopt_dotglob || globignore_set(sh))
                flags |= GLOB_PERIOD;
        int r = glob(pat, flags, NULL, &g);
        strvec res;
        sv_init(&res);
        if (r == 0) {
                for (size_t i = 0; i < g.gl_pathc; i++) {
                        const char* p = g.gl_pathv[i];
                        size_t l = strlen(p);
                        if (sh->shopt_globskipdots) {
                                /* bash never matches . or .. then */
                                if (!strcmp(p, ".") || !strcmp(p, ".."))
                                        continue;
                                if (l >= 2 && !strcmp(p + l - 2, "/."))
                                        continue;
                                if (l >= 3 && !strcmp(p + l - 3, "/.."))
                                        continue;
                        }
                        sv_push(&res, xstrdup(p));
                }
                globfree(&g);
        }
        globignore_filter(sh, &res, 0);
        if (r != 0 || res.len == 0) {
                if (r == 0 || r == GLOB_NOMATCH) {
                        glob_failed(sh, pat, f, out);
                } else {
                        sv_push_owned(out, field_literal(f));
                }
        } else {
                for (size_t i = 0; i < res.len; i++)
                        sv_push_owned(out, res.v[i]);
        }
        free(res.v);
        free(pat);
}

/* ================= public API ================= */

static void finish_fields(shell* sh, xfields* xf, int flags, strvec* out)
{
        xfields split = {0};
        if (flags & XF_SPLIT) {
                for (size_t i = 0; i < xf->len; i++)
                        split_one(sh, &xf->v[i], &split);
        } else {
                int any = 0;
                for (size_t i = 0; i < xf->len; i++) {
                        xfield* f = &xf->v[i];
                        if (f->len == 0 && !f->has_quoted)
                                continue;
                        any = 1;
                        if (flags & XF_GLOB) {
                                glob_field(sh, f, out);
                        } else {
                                sv_push_owned(out, field_literal(f));
                        }
                }
                if (!any) {
                        if (flags & XF_GLOB) {
                                xfield empty = {0};
                                glob_field(sh, &empty, out);
                        } else {
                                sv_push(out, xstrdup(""));
                        }
                }
                return;
        }
        for (size_t i = 0; i < split.len; i++) {
                if (flags & XF_GLOB)
                        glob_field(sh, &split.v[i], out);
                else
                        sv_push_owned(out, field_literal(&split.v[i]));
        }
        xf_free(&split);
}

static word* compile_runtime_word(shell* sh, arena* a, const char* text, int flags,
                                  int* ok);

void expand_word(shell* sh, const char* text, int flags, strvec* out)
{
        arena a;
        arena_init(&a);
        int ok = 0;
        int wflags = WCF_PROCSUB | ((flags & XF_TILDE) ? WCF_TILDE : 0) |
                     ((flags & XF_ASSIGN) ? WCF_ASSIGN : 0);
        word* w = compile_runtime_word(sh, &a, text, wflags, &ok);
        if (ok) {
                expand_word_ir(sh, w, flags, out);
                arena_destroy(&a);
                return;
        }
        arena_destroy(&a);
        /* brace expansion happens at parse time (parser.c); no re-scan here */
        xfields xf = {0};
        expctx e = {
            .sh = sh,
            .xf = &xf,
            .in_dq = 0,
            .depth = 0,
            .tilde_next = (flags & XF_TILDE) ? 1 : 0,
            .assign_mode = (flags & XF_ASSIGN) ? 1 : 0,
        };
        expand_text(&e, text, text + strlen(text));
        finish_fields(sh, &xf, flags, out);
        xf_free(&xf);
}

/* ---- word IR walker ---- */

static void expand_tilde_part(expctx* e, const char* text)
{
        const char* end = text + strlen(text);
        const char* q = text + 1;
        while (q < end && *q != '/' && *q != ':')
                q++;
        char* user = xstrndup(text + 1, (size_t)(q - text - 1));
        const char* home = NULL;
        if (!*user)
                home = var_get_str(e->sh->scope, "HOME");
        else if (!strcmp(user, "+"))
                home = var_get_str(e->sh->scope, "PWD");
        else if (!strcmp(user, "-"))
                home = var_get_str(e->sh->scope, "OLDPWD");
        else {
                struct passwd* pw = getpwnam(user);
                if (pw)
                        home = pw->pw_dir;
        }
        free(user);
        if (home)
                xf_puts(e->xf, home, 1);
        else
                xf_puts(e->xf, text, 0);
}

/* $(<file): bash reads the file without running a subshell */
static int ast_is_input_redirect(command* ast, word** target)
{
        if (!ast || ast->type != CMD_SIMPLE)
                return 0;
        elem* e = ast->u.simple.elems;
        if (!e || e->next || e->type != ELEM_REDIR)
                return 0;
        redirect* r = e->u.r;
        if (r->next || r->type != REDIR_IN)
                return 0;
        *target = r->target;
        return 1;
}

static char* read_file_strip_newlines(const char* path, int* status)
{
        int fd = open(path, O_RDONLY);
        if (fd < 0) {
                warnx_("%s: %s", path, strerror(errno));
                *status = 1;
                return xstrdup("");
        }
        strbuf b;
        sb_init(&b);
        char buf[4096];
        for (;;) {
                ssize_t n = read(fd, buf, sizeof(buf));
                if (n < 0 && errno == EINTR)
                        continue;
                if (n <= 0)
                        break;
                sb_putn(&b, buf, (size_t)n);
        }
        close(fd);
        *status = 0;
        char* r = sb_finish(&b);
        size_t len = strlen(r);
        while (len && r[len - 1] == '\n')
                r[--len] = 0;
        return r;
}

static void expand_parts(expctx* e, word_part* parts)
{
        for (; parts; parts = parts->next) {
                int save = e->in_dq;
                e->in_dq = (parts->quoted || e->force_dq) ? 1 : 0;
                switch (parts->type) {
                case WE_LITERAL:
                        for (size_t i = 0; i < parts->u.lit.len; i++) {
                                char lc = parts->u.lit.text[i];
                                /* 2 = literal source text: glob-active but
                                 * never split */
                                xf_putc(e->xf, lc,
                                        (parts->quoted || e->in_dq) ? 1
                                                                    : (e->oparg ? 0 : 2));
                        }
                        break;
                case WE_PARAM:
                        expand_param_part(e, parts);
                        break;
                case WE_ARITH:
                        expand_arith_part(e, parts->u.arith.text, parts->u.arith.len);
                        break;
                case WE_CMDSUB: {
                        if (parts->nofork && e->sh->run_ast_capture) {
                                char* res = NULL;
                                e->sh->run_ast_capture(e->sh, parts->u.cmdsub.ast, &res);
                                xf_puts(e->xf, res ? res : "", e->in_dq);
                                if (e->in_dq)
                                        xf_mark_quoted(e->xf);
                                free(res);
                                break;
                        }
                        word* ft = NULL;
                        if (ast_is_input_redirect(parts->u.cmdsub.ast, &ft)) {
                                strvec fv;
                                sv_init(&fv);
                                expand_word_ir(e->sh, ft, XF_TILDE, &fv);
                                const char* path = fv.len ? fv.v[0] : "";
                                int status = 1;
                                char* content = read_file_strip_newlines(path, &status);
                                e->sh->subst_status = status;
                                e->sh->last_status = status;
                                xf_puts(e->xf, content, e->in_dq);
                                if (e->in_dq)
                                        xf_mark_quoted(e->xf);
                                free(content);
                                sv_free(&fv);
                                break;
                        }
                        char* res = e->sh->cmdsub_ast ? e->sh->cmdsub_ast(e->sh, parts->u.cmdsub.ast)
                                                      : xstrdup("");
                        /* later expansions on the same command line see the
                         * command substitution's status as $? (bash) */
                        if (e->sh->subst_status >= 0)
                                e->sh->last_status = e->sh->subst_status;
                        xf_puts(e->xf, res, e->in_dq);
                        if (e->in_dq)
                                xf_mark_quoted(e->xf);
                        free(res);
                        break;
                }
                case WE_BACKTICK: {
                        char* res = e->sh->cmdsub_ast ? e->sh->cmdsub_ast(e->sh, parts->u.cmdsub.ast)
                                                      : xstrdup("");
                        /* later expansions on the same command line see the
                         * command substitution's status as $? (bash) */
                        if (e->sh->subst_status >= 0)
                                e->sh->last_status = e->sh->subst_status;
                        xf_puts(e->xf, res, e->in_dq);
                        if (e->in_dq)
                                xf_mark_quoted(e->xf);
                        free(res);
                        break;
                }
                case WE_PROCSUB: {
                        int fds[2] = {-1, -1};
                        if (pipe(fds) == 0) {
                                int child_in = parts->u.procsub.direction ? fds[0] : -1;
                                int child_out = parts->u.procsub.direction ? -1 : fds[1];
                                if (e->sh->spawn_ast) {
                                        pid_t cpid = e->sh->spawn_ast(e->sh, parts->u.procsub.ast,
                                                                      child_in, child_out);
                                        if (cpid > 0)
                                                e->sh->last_bg_pid = cpid; /* $! */
                                }
                                if (parts->u.procsub.direction)
                                        close(fds[0]);
                                else
                                        close(fds[1]);
                                register_procsub_fd(e->sh, parts->u.procsub.direction ? fds[1] : fds[0]);
                        }
                        char buf[64];
                        snprintf(buf, sizeof(buf), "/dev/fd/%d",
                                 parts->u.procsub.direction ? fds[1] : fds[0]);
                        xf_puts(e->xf, buf, 1);
                        break;
                }
                case WE_ANSI_C:
                        xf_puts(e->xf, parts->u.ansi_c.text, 1);
                        break;
                case WE_TILDE:
                        expand_tilde_part(e, parts->u.tilde.text);
                        break;
                }
                e->in_dq = save;
        }
}

void expand_word_ir(shell* sh, word* w, int flags, strvec* out)
{
        if (!w)
                return;
        if (!w->parts) {
                /* no IR: only an explicit empty word still yields a field */
                if (w->explicit_empty) {
                        xfields xf = {0};
                        xf_new_field(&xf);
                        xf_mark_quoted(&xf);
                        finish_fields(sh, &xf, flags, out);
                        xf_free(&xf);
                }
                return;
        }
        xfields xf = {0};
        expctx e = {.sh = sh, .xf = &xf, .in_dq = 0, .depth = 0};
        expand_parts(&e, w->parts);
        if (w->explicit_empty) {
                if (xf.len == 0) {
                        xf_new_field(&xf);
                        xf_mark_quoted(&xf);
                } else if (xf.v[xf.len - 1].len == 0) {
                        xf.v[xf.len - 1].has_quoted = 1;
                }
        }
        finish_fields(sh, &xf, flags, out);
        xf_free(&xf);
}

char* expand_word_to_string_ir(shell* sh, word* w)
{
        if (!w)
                return xstrdup("");
        if (!w->parts)
                return xstrdup(w->explicit_empty ? "" : (w->text ? w->text : ""));
        xfields xf = {0};
        expctx e = {.sh = sh, .xf = &xf, .in_dq = 0, .depth = 0};
        expand_parts(&e, w->parts);
        char* r = join_vals_all(&xf);
        xf_free(&xf);
        return r;
}

static char* pattern_from_xfields(xfields* xf, unsigned char** qmask)
{
        /* join all fields with space (there is normally one) */
        strbuf b;
        sb_init(&b);
        size_t total = 0;
        for (size_t i = 0; i < xf->len; i++)
                total += xf->v[i].len + (i ? 1 : 0);
        unsigned char* q = xmalloc(total + 1);
        size_t k = 0;
        for (size_t i = 0; i < xf->len; i++) {
                if (i) {
                        sb_putc(&b, ' ');
                        q[k++] = 0;
                }
                for (size_t j = 0; j < xf->v[i].len; j++) {
                        sb_putc(&b, xf->v[i].s[j]);
                        q[k++] = xf->v[i].q[j] == 1;
                }
        }
        q[k] = 0;
        *qmask = q;
        return sb_finish(&b);
}

/* compile a runtime string into word IR; *ok is 0 when it is not valid
 * shell word syntax (the caller keeps its raw path as a fallback) */
static word* compile_runtime_word(shell* sh, arena* a, const char* text, int flags,
                                  int* ok)
{
        return parser_compile_string_word(a, text, strlen(text), sh->shopt_extglob,
                                          flags, ok);
}

char* expand_pattern(shell* sh, const char* text, unsigned char** qmask)
{
        arena a;
        arena_init(&a);
        int ok = 0;
        word* w = compile_runtime_word(sh, &a, text, 0, &ok);
        if (ok) {
                char* r = expand_pattern_word(sh, w, qmask);
                arena_destroy(&a);
                return r;
        }
        arena_destroy(&a);
        xfields xf = {0};
        expctx e = {.sh = sh, .xf = &xf, .in_dq = 0, .depth = 0};
        expand_text(&e, text, text + strlen(text));
        char* r = pattern_from_xfields(&xf, qmask);
        xf_free(&xf);
        return r;
}

char* expand_pattern_word(shell* sh, word* w, unsigned char** qmask)
{
        if (!w || !w->parts)
                return expand_pattern(sh, w ? w->text : "", qmask);
        xfields xf = {0};
        expctx e = {.sh = sh, .xf = &xf, .in_dq = 0, .depth = 0};
        expand_parts(&e, w->parts);
        char* r = pattern_from_xfields(&xf, qmask);
        xf_free(&xf);
        return r;
}

char* expand_assignment_value(shell* sh, const char* rhs)
{
        arena a;
        arena_init(&a);
        int ok = 0;
        word* w = compile_runtime_word(sh, &a, rhs, WCF_TILDE | WCF_ASSIGN | WCF_PROCSUB, &ok);
        if (ok) {
                char* r = expand_word_to_string_ir(sh, w);
                arena_destroy(&a);
                return r;
        }
        arena_destroy(&a);
        xfields xf = {0};
        expctx e = {.sh = sh, .xf = &xf, .in_dq = 0, .depth = 0, .tilde_next = 1, .assign_mode = 1};
        expand_text(&e, rhs, rhs + strlen(rhs));
        char* r = join_vals_all(&xf);
        xf_free(&xf);
        return r;
}

char* expand_to_string(shell* sh, const char* text)
{
        arena a;
        arena_init(&a);
        int ok = 0;
        /* no tilde or process substitution in arithmetic/name contexts */
        word* w = compile_runtime_word(sh, &a, text, 0, &ok);
        if (ok) {
                char* r = expand_word_to_string_ir(sh, w);
                arena_destroy(&a);
                return r;
        }
        arena_destroy(&a);
        xfields xf = {0};
        expctx e = {.sh = sh, .xf = &xf, .in_dq = 0, .depth = 0, .no_procsub = 1};
        expand_text(&e, text, text + strlen(text));
        char* r = join_vals_all(&xf);
        xf_free(&xf);
        return r;
}

void assign_name_value(shell* sh, const char* nref, const char* value)
{
        char* name = xstrdup(nref);
        char* sub = NULL;
        char* br = strchr(name, '[');
        if (br) {
                char* rb = strrchr(br, ']');
                if (rb) {
                        *rb = 0;
                        sub = br + 1;
                        *br = 0;
                }
        }
        char* rsub = NULL;
        var* v = var_resolve(sh->scope, name, sub, &rsub);
        const char* eff = rsub ? rsub : sub;
        if (!v) {
                if (var_nameref_conflict())
                        sh_error(sh, 1, "%s: not a valid identifier", name);
                v = var_set(sh->scope, name);
        }
        if (eff) {
                if (v->attrs & V_ASSOC) {
                        char* key = expand_to_string(sh, eff);
                        var_assoc_set(v, key, value);
                        free(key);
                } else {
                        int err = 0;
                        char* se = expand_to_string(sh, eff);
                        intmax_t idx = arith_eval(sh, se, &err);
                        free(se);
                        if (idx < 0)
                                idx += var_array_max(v) + 1;
                        if (idx < 0)
                                idx = 0;
                        var_array_set(v, (size_t)idx, value);
                }
        } else if (v->attrs & V_ARRAY) {
                var_array_set(v, 0, value);
        } else if (v->attrs & V_ASSOC) {
                var_assoc_set(v, "0", value);
        } else {
                free(v->value);
                v->value = xstrdup(value);
        }
        free(rsub);
        free(name);
}

char* expand_heredoc(shell* sh, const char* body)
{
        xfields xf = {0};
        expctx e = {.sh = sh, .xf = &xf, .in_dq = 1, .depth = 0};
        const char* p = body;
        const char* end = body + strlen(body);
        while (p < end) {
                if (*p == '\\') {
                        if (p + 1 < end) {
                                char n = p[1];
                                if (n == '$' || n == '`' || n == '\\') {
                                        xf_putc(&xf, n, 1);
                                        p += 2;
                                        continue;
                                }
                                if (n == '\n') {
                                        p += 2;
                                        continue;
                                }
                        }
                        xf_putc(&xf, '\\', 1);
                        p++;
                        continue;
                }
                if (*p == '`') {
                        p = expand_backtick(&e, p, end);
                        continue;
                }
                if (*p == '$') {
                        p = expand_dollar(&e, p, end);
                        continue;
                }
                xf_putc(&xf, *p, 1);
                p++;
        }
        char* r = join_vals_all(&xf);
        xf_free(&xf);
        return r;
}
