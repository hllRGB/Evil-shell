// vim: set sw=8 ts=8 et:
#include "expand.h"

#include <sys/random.h>

#include "arith.h"
#include "evil_readline.h"
#include "brace.h"
#include "builtins.h"
#include "exec.h"
#include "param.h"
#include "parser.h"
#include "pattern.h"

/* ================= xfields ================= */

#define XF_INIT_CAP 32

#define SW_MAX_PARTS 16

/* ================= parameter references ================= */

static pval get_named(shell* nonnull sh, const char* nonnull name, const char* nullable sub,
                      int len_mode, int* nonnull at, int* nonnull star);

static void check_nounset(expctx* nonnull e, const char* nonnull name, param_op op,
                          pval* nonnull v, int at, int star);

static void expand_parts(expctx* nonnull e, const word_part* nullable parts);
static char* nonnull expand_word_to_string_ir_ex(shell* nonnull sh, const word* nullable w,
                                                 int arith_protect);

static void glob_field(shell* nonnull sh, arena* nullable a, xfield* nonnull f, strvec* nonnull out);

static char* nonnull out_strndup(arena* nullable a, const char* nonnull s, size_t n);

/* recursive pathname expansion with our own pattern matcher (extglob) */
static void glob_walk(shell* nonnull sh, arena* nullable a, const char* nullable pat,
                      const unsigned char* nonnull q, const char* nonnull dir, strvec* nonnull out, int depth);

static word* nullable compile_runtime_word(shell* nonnull sh, arena* nonnull a, const char* nonnull text, int flags,
                                           int* nonnull ok);

static arena* nonnull xf_arena(shell* nonnull sh)
{
        return &sh->ec.xf_arena;
}

static void xfs_init(xfields* nonnull x, arena* nonnull a)
{
        x->v = NULL;
        x->len = 0;
        x->cap = 0;
        x->a = a;
}

static void xf_new_field(xfields* nonnull x)
{
        if (x->len == x->cap) {
                size_t nc = x->cap ? x->cap * 2 : 4;
                xfield* nullable nv = arena_alloc(x->a, nc * sizeof(*nv));
                if (x->len)
                        memcpy(nv, x->v, x->len * sizeof(*nv));
                x->v = nv;
                x->cap = nc;
        }
        memset(&x->v[x->len++], 0, sizeof(xfield));
}

static void xf_grow(xfields* nonnull x, xfield* nonnull f, size_t need)
{
        if (f->len + need + 1 <= f->cap)
                return;
        size_t nc = f->cap ? f->cap * 2 : XF_INIT_CAP;
        while (nc < f->len + need + 1)
                nc *= 2;
        char* nonnull ns = arena_alloc(x->a, nc * 2);
        unsigned char* nonnull nq = (unsigned char*)(ns + nc);
        if (f->len) {
                memcpy(ns, f->s, f->len);
                memcpy(nq, f->q, f->len);
        }
        f->s = ns;
        f->q = nq;
        f->cap = nc;
}

/* conservative glob-magic test: '(' covers extglob forms */
static int glob_candidate_char(unsigned char c)
{
        return c == '*' || c == '?' || c == '[' || c == '(';
}

static int has_glob_candidate(const char* nonnull s, size_t n)
{
        for (size_t i = 0; i < n; i++)
                if (glob_candidate_char((unsigned char)s[i]))
                        return 1;
        return 0;
}

/* Append N bytes that share one quoting state to the current xfield.
 *
 * xfields is bash's expanded-word accumulator: each field carries its text
 * plus a parallel q-mask saying which bytes are quoted (bash word.c:
 * W_HASQUOTEDNULL / Q_CHAR markers).  QUOTED=1 marks bytes quoted (protected
 * from splitting/globbing, and marks the field has_quoted so an empty quoted
 * field survives); QUOTED=2 is the literal-but-glob-active state used for
 * pattern text; QUOTED=0 is unquoted.  A glob-active byte marks has_glob so
 * later globbing only runs where actually needed.
 *
 * Resources: bytes are copied into x->v[last] whose s/q arrays are owned by
 * x's arena (caller-provided; valid until xf_free/arena restore); the
 * pointers in x->v[] are invalidated by later xf_grow calls but are not
 * retained outside this file. */
static void xf_put_run(xfields* nonnull x, const char* nonnull s, size_t n, int quoted)
{
        if (n == 0)
                return;
        if (x->len == 0)
                xf_new_field(x);
        xfield* nonnull f = &x->v[x->len - 1];
        xf_grow(x, f, n);
        memcpy(f->s + f->len, s, n);
        memset(f->q + f->len, quoted, n); /* 2 = glob-active literal */
        f->len += n;
        f->s[f->len] = '\0';
        if (quoted == 1)
                f->has_quoted = 1;
        else if (has_glob_candidate(s, n))
                f->has_glob = 1;
}

/* NUL-terminated convenience wrapper; NULL/empty appends nothing */
static void xf_puts(xfields* nonnull x, const char* nullable s, int quoted)
{
        if (!s)
                return;
        xf_put_run(x, s, strlen(s), quoted);
}

static void xf_mark_quoted(xfields* nonnull x)
{
        if (x->len == 0)
                xf_new_field(x);
        x->v[x->len - 1].has_quoted = 1;
}

/* Q_ARITH protection set (design-intent P8 / bash expand_array_subscript):
 * these eight characters in an expansion result get a backslash so they do
 * not change arithmetic/subscript token boundaries. */
#define Q_ARITH_SPECIAL "[]$`~\\'\""

/* append an expansion result; under Q_ARITH copy any special char escaped */
static void emit_res(expctx* nonnull e, const char* nullable s, int quoted)
{
        if (!s)
                return;
        if (!e->arith_protect) {
                xf_puts(e->xf, s, quoted);
                return;
        }
        strbuf b;
        sb_init(&b);
        for (const char* nonnull p = s; *p; p++) {
                if (strchr(Q_ARITH_SPECIAL, *p))
                        sb_putc(&b, '\\');
                sb_putc(&b, *p);
        }
        xf_puts(e->xf, b.s ? b.s : "", quoted);
        sb_free(&b);
}

/* escape one heap string with the Q_ARITH protection set (fast paths) */
static char* nonnull q_arith_escape_dup(const char* nonnull s)
{
        if (!strpbrk(s, Q_ARITH_SPECIAL))
                return xstrdup(s);
        strbuf b;
        sb_init(&b);
        for (const char* nonnull p = s; *p; p++) {
                if (strchr(Q_ARITH_SPECIAL, *p))
                        sb_putc(&b, '\\');
                sb_putc(&b, *p);
        }
        return sb_finish(&b);
}

static void xf_break(xfields* nonnull x)
{
        xf_new_field(x);
}

static void xf_free(xfields* nonnull x)
{
        /* all storage lives in the expansion arena, reclaimed by arena_restore */
        xfs_init(x, x->a);
}

/* ================= small helpers ================= */

/* format V as decimal into BUF (at least 24 bytes), return length */
static size_t itoa_buf(char* nonnull buf, intmax_t v)
{
        char tmp[24];
        char* end = tmp + sizeof(tmp);
        char* p = end - 1;
        *p = '\0';
        uintmax_t u = v < 0 ? (uintmax_t)(-(v + 1)) + 1 : (uintmax_t)v;
        do {
                *--p = (char)('0' + u % 10);
                u /= 10;
        } while (u);
        if (v < 0)
                *--p = '-';
        size_t n = (size_t)(end - 1 - p);
        memcpy(buf, p, n + 1);
        return n;
}

static const char* nonnull shell_ifs(shell* nonnull sh)
{
        /* cache the binding; in-place value changes keep the same var* */
        static var_scope* cached_scope;
        static var* cached_v;
        static unsigned long cached_gen;
        static int cached;
        var_scope* nonnull scope = sh->scope;
        if (!cached || cached_scope != scope || cached_gen != var_generation()) {
                cached_v = var_find(scope, "IFS");
                cached_scope = scope;
                cached_gen = var_generation();
                cached = 1;
        }
        var* nullable v = cached_v;
        if (v && !(v->attrs & (V_NAMEREF | V_ARRAY | V_ASSOC)))
                return v->value ? v->value : " \t\n";
        const char* nullable s = var_get_str(scope, "IFS");
        return s ? s : " \t\n";
}

static int default_ifs(const char* nonnull ifs)
{
        return ifs[0] == ' ' && ifs[1] == '\t' && ifs[2] == '\n' && ifs[3] == '\0';
}

static int value_has_ifs(const char* nonnull s, size_t n, const char* nonnull ifs)
{
        if (default_ifs(ifs)) {
                for (size_t i = 0; i < n; i++)
                        if (s[i] == ' ' || s[i] == '\t' || s[i] == '\n')
                                return 1;
                return 0;
        }
        for (size_t i = 0; i < n; i++)
                if (s[i] && strchr(ifs, (int)(unsigned char)s[i]))
                        return 1;
        return 0;
}

/* every byte a single-byte character: the multibyte helpers degenerate */
static int str_ascii(const char* nonnull s)
{
        for (; *s; s++)
                if ((unsigned char)*s >= 0x80)
                        return 0;
        return 1;
}

static size_t str_char_len_ex(const char* nonnull s, int* nonnull ascii_out)
{
        size_t n = 0;
        for (; *s; s++, n++)
                if ((unsigned char)*s >= 0x80) {
                        *ascii_out = 0;
                        return n + mb_str_len(s);
                }
        *ascii_out = 1;
        return n;
}

static size_t str_char_len(const char* nonnull s)
{
        int ascii;
        return str_char_len_ex(s, &ascii);
}

static size_t str_byte_off(const char* nonnull s, size_t idx, size_t n, int ascii)
{
        if (!ascii)
                return mb_byte_off(s, idx);
        return idx < n ? idx : n;
}

/* one character's byte count, ASCII without the locale call */
static size_t char_bytes_fast(const char* nonnull s)
{
        if (*s && (unsigned char)*s < 0x80)
                return 1;
        return mb_char_bytes(s);
}

static char* nonnull join_vals(char* nonnull* nullable v, size_t n, const char* nonnull sep)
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

static char* nonnull join_vals_all(xfields* nonnull x)
{
        if (x->len == 1 && !x->v[0].s)
                return xstrdup("");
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

/* ================= command scratch =================
 * Short-lived temporaries go to the per-command arena while exec_command()
 * runs: they are reclaimed in bulk when the outermost command finishes and
 * must never be freed individually. Outside command execution (startup
 * files, prompts) the helpers fall back to the heap with the usual
 * ownership. */

static void* nonnull sc_alloc(shell* nonnull sh, size_t n)
{
        arena* nullable a = sh_scratch_arena(sh);
        return a ? arena_alloc(a, n) : xmalloc(n);
}

static char* nonnull sc_strdup(shell* nonnull sh, const char* nonnull s)
{
        arena* nullable a = sh_scratch_arena(sh);
        return a ? arena_strdup(a, s) : xstrdup(s);
}

static char* nonnull sc_strndup(shell* nonnull sh, const char* nonnull s, size_t n)
{
        arena* nullable a = sh_scratch_arena(sh);
        return a ? arena_strndup(a, s, n) : xstrndup(s, n);
}

/* take a heap string into scratch: the caller must not free the result */
static char* nonnull sc_take(shell* nonnull sh, char* nonnull s)
{
        arena* nullable a = sh_scratch_arena(sh);
        if (!a)
                return s;
        char* nonnull r = arena_strdup(a, s);
        free(s);
        return r;
}

/* release a scratch string: only heap-backed ones are freed */
static void sc_free(shell* nonnull sh, void* nullable p)
{
        if (p && !sh_scratch_arena(sh))
                free(p);
}

static int pattern_match(shell* nonnull sh, const char* nonnull pat, const unsigned char* nonnull q, const char* nonnull str)
{
        if (sh->shopts.extglob)
                return sh_match_extglob(pat, q, str);
        return sh_match(pat, q, str);
}

/* ================= pval ================= */

static void pval_grow(pval* nonnull p)
{
        if (p->n == p->cap) {
                p->cap = p->cap ? p->cap * 2 : 4;
                if (p->a) {
                        char* nonnull* nonnull nv = arena_alloc(p->a, p->cap * sizeof(char*));
                        intmax_t* nonnull ni = arena_alloc(p->a, p->cap * sizeof(intmax_t));
                        if (p->n) {
                                memcpy(nv, p->v, p->n * sizeof(char*));
                                memcpy(ni, p->idx, p->n * sizeof(intmax_t));
                        }
                        p->v = nv;
                        p->idx = ni;
                } else {
                        p->v = xrealloc(p->v, p->cap * sizeof(char*));
                        p->idx = xrealloc(p->idx, p->cap * sizeof(intmax_t));
                }
        }
}

static void pval_push(pval* nonnull p, const char* nullable s)
{
        pval_grow(p);
        p->idx[p->n] = (intmax_t)p->n;
        p->v[p->n++] = p->a ? arena_strdup(p->a, s ? s : "") : xstrdup(s ? s : "");
}

/* push with an array index; marks the whole pval as indexed */
static void pval_push_idx(pval* nonnull p, const char* nullable s, intmax_t idx)
{
        if (!p->indexed) {
                p->indexed = 1;
                for (size_t i = 0; i < p->n; i++)
                        p->idx[i] = (intmax_t)i;
        }
        pval_grow(p);
        p->idx[p->n] = idx;
        p->v[p->n++] = p->a ? arena_strdup(p->a, s ? s : "") : xstrdup(s ? s : "");
}

static void pval_push_owned(pval* nonnull p, char* nonnull s)
{
        if (p->a) {
                /* scratch memory is reclaimed in bulk: copy, then drop the
                 * heap original so the single ownership rule still holds */
                char* nonnull cp = arena_strdup(p->a, s);
                free(s);
                s = cp;
        }
        pval_grow(p);
        p->idx[p->n] = (intmax_t)p->n;
        p->v[p->n++] = s;
}

static void pval_set(pval* nonnull p, size_t i, char* nonnull owned)
{
        if (p->a) {
                p->v[i] = arena_strdup(p->a, owned);
                free(owned);
                return;
        }
        free(p->v[i]);
        p->v[i] = owned;
}

static void pval_free(pval* nonnull p)
{
        arena* nullable a = p->a;
        if (!a) {
                for (size_t i = 0; i < p->n; i++)
                        free(p->v[i]);
                free(p->v);
                free(p->idx);
        }
        memset(p, 0, sizeof(*p));
        p->a = a;
}

static int pval_null(pval* nonnull p)
{
        if (p->n == 0)
                return 1;
        if (p->n == 1 && !p->v[0][0])
                return 1;
        return 0;
}

/* ================= expansion context ================= */

static void register_procsub_fd(shell* nonnull sh, int fd)
{
        if (fd >= 0) {
                if (sh->ec.procsub_n == sh->ec.procsub_cap) {
                        sh->ec.procsub_cap = sh->ec.procsub_cap ? sh->ec.procsub_cap * 2 : 8;
                        sh->ec.procsub_fds = xrealloc(sh->ec.procsub_fds,
                                                      (size_t)sh->ec.procsub_cap * sizeof(int));
                }
                sh->ec.procsub_fds[sh->ec.procsub_n++] = fd;
        }
}

/* $- : the enabled flags in bash's table order */
static char* nonnull option_string(shell* nonnull sh)
{
        strbuf b;
        sb_init(&b);
        if (sh->opts.allexport)
                sb_putc(&b, 'a');
        if (sh->opts.notify)
                sb_putc(&b, 'b');
        if (sh->opts.errexit)
                sb_putc(&b, 'e');
        if (sh->opts.noglob)
                sb_putc(&b, 'f');
        if (sh->opts.hashall)
                sb_putc(&b, 'h');
        if (sh->sess.interactive)
                sb_putc(&b, 'i');
        if (sh->opts.keyword)
                sb_putc(&b, 'k');
        /* p, r, H are not tracked */
        if (sh->opts.monitor)
                sb_putc(&b, 'm');
        if (sh->opts.noexec)
                sb_putc(&b, 'n');
        if (shell_option_on(sh, "privileged"))
                sb_putc(&b, 'p');
        if (sh->opts.restricted)
                sb_putc(&b, 'r');
        if (sh->opts.onecmd)
                sb_putc(&b, 't');
        if (sh->opts.nounset)
                sb_putc(&b, 'u');
        if (sh->opts.verbose)
                sb_putc(&b, 'v');
        if (sh->opts.xtrace)
                sb_putc(&b, 'x');
        if (sh->opts.braceexpand)
                sb_putc(&b, 'B');
        if (sh->opts.noclobber)
                sb_putc(&b, 'C');
        if (sh->opts.errtrace)
                sb_putc(&b, 'E');
        if (shell_option_on(sh, "histexpand"))
                sb_putc(&b, 'H');
        if (sh->opts.physical)
                sb_putc(&b, 'P');
        if (sh->opts.functrace)
                sb_putc(&b, 'T');
        if (sh->ps.mode_c)
                sb_putc(&b, 'c');
        if (sh->ps.mode_s)
                sb_putc(&b, 's');
        return sb_finish(&b);
}

static char* nonnull assign_named(shell* nonnull sh, pref* nonnull r, const char* nonnull value)
{
        if (!strcmp(r->name, "@") || !strcmp(r->name, "*") ||
            (r->has_sub && (!strcmp(r->sub, "@") || !strcmp(r->sub, "*"))) ||
            sh_var_noassign(sh, r->name))
                return xstrdup(value);
        var* nonnull v = var_set(sh->scope, r->name);
        int append = 0;
        char* nonnull cv = sh_convert_value(sh, v, value, &append);
        if (r->has_sub) {
                if (v->attrs & V_ASSOC) {
                        char* nonnull key = expand_to_string(sh, r->sub);
                        var_assoc_set(v, key, cv);
                        free(key);
                } else {
                        intmax_t idx = 0;
                        int er = sh_eval_subscript(sh, r->sub, &idx);
                        if (er)
                                sh_expand_error(sh, 1, "bad array subscript: %s", r->sub);
                        if (idx < 0)
                                idx += var_array_max(v) + 1;
                        if (idx < 0)
                                sh_expand_error(sh, 1, "%s: bad array subscript", r->name);
                        var_array_set(v, (size_t)idx, cv);
                }
        } else if (v->attrs & V_ARRAY) {
                var_array_set(v, 0, cv);
        } else if (v->attrs & V_ASSOC) {
                var_assoc_set(v, "0", cv);
        } else {
                free(v->value);
                v->value = xstrdup(cv);
        }
        if (v->name[0] == 'L')
                sh_locale_var_changed(sh, v->name);
        return cv;
}

/* Push every element of V into OUT.
 *
 * Used for ${v[@]} / ${v[*]} (and the prefix form *_"${v[@]}"): bash splices
 * the element list in subscript order for indexed arrays, in insertion
 * order for associative arrays, and a scalar behaves as a one-element list.
 * Indexed elements carry their index (pval_push_idx) because
 * ${!v[@]} / slice operations need it later; associative/scalar elements
 * are plain values.
 *
 * Resources: OUT gains borrowed pointers to strings owned by V's storage
 * (valid while V lives / until the value is reassigned); OUT's own arena is
 * set by the caller. */
static void pval_push_var_values(pval* nonnull out, var* nonnull v)
{
        if (v->attrs & V_ASSOC) {
                for (size_t i = 0; i < v->assoc_len; i++)
                        pval_push(out, v->assoc[i].val);
        } else if (v->attrs & V_ARRAY) {
                var_array_iter it;
                intmax_t ai;
                char* nonnull av;
                var_array_iter_init(&it, v);
                while (var_array_iter_next(&it, &ai, &av))
                        pval_push_idx(out, av, ai);
        } else if (v->value) {
                pval_push(out, v->value);
        }
}

/* Join an already-collected option list into the colon-separated string
 * bash exposes as $BASHOPTS / $SHELLOPTS: each list producer sorts by name
 * and this adds the `:' separators.
 *
 * Resources: frees OPTIONS and its strings (sv_free); the returned string
 * is heap-owned and handed to OUT (pval_push_owned). */
static void pval_push_option_list(pval* nonnull out, strvec* nonnull opts)
{
        strbuf b;
        sb_init(&b);
        for (size_t i = 0; i < opts->len; i++) {
                if (i)
                        sb_putc(&b, ':');
                sb_puts(&b, opts->v[i]);
        }
        sv_free(opts);
        pval_push_owned(out, sb_finish(&b));
}

static void collect_prefix_names(shell* nonnull sh, const char* nonnull prefix, pval* nonnull out)
{
        size_t plen = strlen(prefix);
        strvec names;
        sv_init(&names);
        names.a = sh_scratch_arena(sh);
        for (var_scope* nullable s = sh->scope; s; s = s->parent) {
                for (size_t i = 0; i < s->nbuckets; i++) {
                        for (var* nullable v = s->buckets[i]; v; v = v->next) {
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
                                char* nullable t = names.v[i];
                                names.v[i] = names.v[j];
                                names.v[j] = t;
                        }
        for (size_t i = 0; i < names.len; i++)
                pval_push_owned(out, names.v[i]);
}

static pval get_named(shell* nonnull sh, const char* nonnull name, const char* nullable sub,
                      int len_mode, int* nonnull at, int* nonnull star)
{
        pval r = {0};
        r.a = sh_scratch_arena(sh);
        *at = *star = 0;
        /* bash initializes the BASH_ARGC/BASH_ARGV main frame lazily on the
         * first top-level read when extdebug is off */
        if ((!strcmp(name, "BASH_ARGC") || !strcmp(name, "BASH_ARGV")) &&
            !sh->shopts.extdebug && sh->cf.func_depth == 0 && !sh->cf.args_seeded)
                sh_args_init(sh);
        if (!strcmp(name, "DIRSTACK"))
                sh_dirstack_sync(sh);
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
                        for (int i = 0; i < sh->cf.argc; i++)
                                pval_push(&r, sh->cf.argv[i]);
                        return r;
                }
                var* nullable v = var_find(sh->scope, name);
                if (!v || (v->attrs & V_NAMEREF))
                        return r;
                pval_push_var_values(&r, v);
                return r;
        }

        if (!sub && !strcmp(name, "LINENO")) {
                /* always dynamic: the line of the command being executed,
                 * or the triggering line inside a trap */
                int line = sh->ps.trap_lineno > 0 ? sh->ps.trap_lineno : sh->ps.current_line;
                char lbuf[24];
                itoa_buf(lbuf, line > 0 ? line : 0);
                pval_push(&r, lbuf);
                return r;
        }
        if (!sub && !strcmp(name, "BASHOPTS")) {
                strvec opts;
                sv_init(&opts);
                opts.a = sh_scratch_arena(sh);
                shopt_all(sh, &opts);
                pval_push_option_list(&r, &opts);
                return r;
        }
        if (!sub && !strcmp(name, "SHELLOPTS")) {
                strvec opts;
                sv_init(&opts);
                opts.a = sh_scratch_arena(sh);
                setopt_all(sh, &opts);
                pval_push_option_list(&r, &opts);
                return r;
        }
        if (!sub) {
                char ibuf[24];
                if (!strcmp(name, "?")) {
                        itoa_buf(ibuf, sh->lc.status);
                        pval_push(&r, ibuf);
                        return r;
                }
                if (!strcmp(name, "$")) {
                        itoa_buf(ibuf, sh->proc.pid);
                        pval_push(&r, ibuf);
                        return r;
                }
                if (!strcmp(name, "!")) {
                        if (sh->lc.bg_pid > 0) {
                                itoa_buf(ibuf, sh->lc.bg_pid);
                                pval_push(&r, ibuf);
                        }
                        return r;
                }
                if (!strcmp(name, "#")) {
                        itoa_buf(ibuf, sh->cf.argc);
                        pval_push(&r, ibuf);
                        return r;
                }
                if (!strcmp(name, "-")) {
                        char* nonnull s = option_string(sh);
                        pval_push_owned(&r, s);
                        return r;
                }
                if (!strcmp(name, "_")) {
                        /* a real variable (e.g. for-loop variable) wins */
                        var* nullable uv = var_find(sh->scope, "_");
                        if (uv && uv->value)
                                pval_push(&r, uv->value);
                        else if (sh->lc.arg)
                                pval_push(&r, sh->lc.arg);
                        return r;
                }
                if (!strcmp(name, "0")) {
                        pval_push(&r, sh->cf.argv0 ? sh->cf.argv0 : "evil");
                        return r;
                }
                if (name[0] && strspn(name, "0123456789") == strlen(name)) {
                        intmax_t idx = 0;
                        if (sh_parse_int(name, 10, 1, sh->cf.argc, &idx))
                                pval_push(&r, sh->cf.argv[idx - 1]);
                        return r;
                }
                /* RANDOM and SECONDS stay dynamic even when assigned */
                if (!strcmp(name, "RANDOM")) {
                        itoa_buf(ibuf, sh_random_next(sh));
                        pval_push(&r, ibuf);
                        return r;
                }
                if (!strcmp(name, "SECONDS")) {
                        itoa_buf(ibuf, (intmax_t)(time(NULL) - sh->start_time));
                        pval_push(&r, ibuf);
                        return r;
                }
                if (!strcmp(name, "SRANDOM")) {
                        unsigned rv = 0;
                        if (getrandom(&rv, sizeof(rv), 0) != (ssize_t)sizeof(rv)) {
                                struct timespec ts;
                                clock_gettime(CLOCK_REALTIME, &ts);
                                rv = (unsigned)ts.tv_nsec ^ (unsigned)ts.tv_sec ^ (unsigned)sh->proc.pid;
                        }
                        itoa_buf(ibuf, (intmax_t)rv);
                        pval_push(&r, ibuf);
                        return r;
                }
                if (!strcmp(name, "EPOCHREALTIME")) {
                        struct timespec ts;
                        clock_gettime(CLOCK_REALTIME, &ts);
                        char tbuf[48];
                        snprintf(tbuf, sizeof(tbuf), "%lld.%06ld",
                                 (long long)ts.tv_sec, (long)(ts.tv_nsec / 1000));
                        pval_push(&r, tbuf);
                        return r;
                }
                if (!strcmp(name, "BASH_ARGV0")) {
                        pval_push(&r, sh->cf.argv0 ? sh->cf.argv0 : "evil");
                        return r;
                }
                if (!strcmp(name, "BASH_COMMAND") && sh->ec.bc_dynamic) {
                        pval_push(&r, sh_bash_command(sh));
                        return r;
                }
                var* nullable v = var_find(sh->scope, name);
                if (!v) {
                        if (!strcmp(name, "LINENO")) {
                                pval_push(&r, "0");
                                return r;
                        }
                        if (!strcmp(name, "PPID")) {
                                itoa_buf(ibuf, getppid());
                                pval_push(&r, ibuf);
                                return r;
                        }
                        if (!strcmp(name, "BASHPID")) {
                                itoa_buf(ibuf, getpid());
                                pval_push(&r, ibuf);
                                return r;
                        }
                        if (!strcmp(name, "UID")) {
                                itoa_buf(ibuf, getuid());
                                pval_push(&r, ibuf);
                                return r;
                        }
                        if (!strcmp(name, "EUID")) {
                                itoa_buf(ibuf, geteuid());
                                pval_push(&r, ibuf);
                                return r;
                        }
                        if (!strcmp(name, "EPOCHSECONDS")) {
                                itoa_buf(ibuf, (intmax_t)time(NULL));
                                pval_push(&r, ibuf);
                                return r;
                        }
                }
        }

        char* nullable rsub = NULL;
        var* nullable v = var_resolve(sh->scope, name, sub, &rsub, NULL);
        if (!v || (v->attrs & V_NAMEREF)) {
                free(rsub);
                return r;
        }
        sh_bash_command_sync(sh, v);
        const char* nullable usub = rsub ? rsub : sub;

        /* a nameref target may itself carry @ or * */
        if (usub && !strcmp(usub, "@"))
                *at = 1;
        else if (usub && !strcmp(usub, "*"))
                *star = 1;
        if ((*at || *star) && v) {
                pval_push_var_values(&r, v);
                free(rsub);
                return r;
        }

        if (usub) {
                if (v->attrs & V_ASSOC) {
                        char* nonnull key = expand_to_string(sh, usub);
                        char* nullable val = var_assoc_get(v, key);
                        if (val)
                                pval_push(&r, val);
                        free(key);
                } else {
                        intmax_t idx = 0;
                        int er = sh_eval_subscript(sh, usub, &idx);
                        if (er)
                                sh_expand_error(sh, 1, "bad array subscript: %s", usub);
                        intmax_t ridx = idx;
                        if ((v->attrs & V_ARRAY) && ridx < 0) {
                                intmax_t max = var_array_max(v);
                                ridx = (max == INTMAX_MAX)
                                           ? INTMAX_MAX + (ridx + 1)
                                           : (ridx < -(max + 1) ? -1 : ridx + max + 1);
                                if (ridx < 0) {
                                        if (len_mode)
                                                sh_expand_error(sh, 1, "[%s]: bad array subscript", usub);
                                        warnx_("%s: bad array subscript", v->name);
                                }
                        }
                        if (v->attrs & V_ARRAY) {
                                char* nullable av =
                                    ridx < 0 ? NULL : var_array_get(v, ridx);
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
                char* nullable av = var_array_get(v, 0);
                if (av)
                        pval_push(&r, av);
        } else if (v->attrs & V_ASSOC) {
                char* nullable val = var_assoc_get(v, "0");
                if (val)
                        pval_push(&r, val);
        } else if (v->value) {
                pval_push(&r, v->value);
        }
        free(rsub);
        return r;
}

/* ================= pattern operations ================= */

/* index of OFF in the boundary table, SIZE_MAX if it is not a boundary */
static size_t bd_find(const size_t* nonnull bd, size_t nb, size_t off)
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
static int pat_literal(const char* nonnull pat, const unsigned char* nonnull q)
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
static size_t* nonnull char_boundaries(shell* nonnull sh, const char* nonnull s, size_t* nonnull count_out)
{
        size_t n = str_char_len(s);
        size_t* nonnull b = sc_alloc(sh, (n + 1) * sizeof(size_t));
        b[0] = 0;
        size_t off = 0;
        for (size_t i = 0; i < n; i++) {
                off += char_bytes_fast(s + off);
                b[i + 1] = off;
        }
        *count_out = n + 1;
        return b;
}

static void remove_prefix(shell* nonnull sh, char* nonnull* nonnull sp, sh_pat* nonnull cp, int longest)
{
        char* nonnull s = *sp;
        size_t best = sh_pat_prefix_len(cp, s, strlen(s), longest);
        if (best == SIZE_MAX || best == 0)
                return;
        char* nonnull n = sc_strdup(sh, s + best);
        sc_free(sh, s);
        *sp = n;
}

static void remove_suffix(shell* nonnull sh, char* nonnull* nonnull sp, sh_pat* nonnull cp, int longest)
{
        char* nonnull s = *sp;
        size_t total = strlen(s);
        size_t best = sh_pat_suffix_start(cp, s, total, longest);
        if (best == SIZE_MAX || best == total)
                return;
        char* nonnull n = sc_strndup(sh, s, best);
        sc_free(sh, s);
        *sp = n;
}

/* bash's strcreplace(): \& is a literal &, \\ a literal backslash, an
 * unescaped & is the match when patsub_replacement is enabled. The parser
 * leaves WCF_REPL backslash escapes in the word; rq marks quoted characters. */
static void sb_put_repl(strbuf* nonnull out, const char* nonnull repl, const unsigned char* nullable rq,
                        int expand, const char* nonnull match, size_t mlen)
{
        for (size_t i = 0; repl[i];) {
                char c = repl[i];
                if (c == '\\') {
                        char n = repl[i + 1];
                        if (n == '&' || n == '\\') {
                                if (expand || (!rq || (!rq[i] && !rq[i + 1]))) {
                                        sb_putc(out, n);
                                        i += 2;
                                        continue;
                                }
                        }
                        sb_putc(out, c);
                        i++;
                } else if (c == '&' && expand) {
                        sb_putn(out, match, mlen);
                        i++;
                } else {
                        sb_putc(out, c);
                        i++;
                }
        }
}

/* quote_string_for_repl(): quoted & and \ are escaped with a backslash so
 * strcreplace() treats them literally */
static char* nonnull patsub_prepare_repl(const char* nonnull repl, const unsigned char* nullable rq)
{
        strbuf b;
        sb_init(&b);
        for (size_t i = 0; repl[i]; i++) {
                if (rq && rq[i] && (repl[i] == '&' || repl[i] == '\\'))
                        sb_putc(&b, '\\');
                sb_putc(&b, repl[i]);
        }
        return sb_finish(&b);
}

static void replace_pat(shell* nonnull sh, char* nonnull* nonnull sp, sh_pat* nonnull cp,
                        const char* nonnull pat, const char* nonnull repl,
                        const unsigned char* nullable rq, int expand, int global, int mode)
{
        char* nonnull s = *sp;
        strbuf out;
        sb_init(&out);

        if (!s[0] && pat[0] && sh_pat_match(cp, "")) {
                sb_put_repl(&out, repl, rq, expand, s, 0);
                sc_free(sh, s);
                *sp = sc_take(sh, sb_finish(&out));
                return;
        }

        if (mode == 1 || mode == 2) { /* prefix / suffix: boundaries are not needed */
                size_t total = strlen(s);
                size_t best = mode == 1 ? sh_pat_prefix_len(cp, s, total, 1)
                                        : sh_pat_suffix_start(cp, s, total, 1);
                if (best != SIZE_MAX) {
                        if (mode == 1) {
                                sb_put_repl(&out, repl, rq, expand, s, best);
                                sb_puts(&out, s + best);
                        } else {
                                sb_putn(&out, s, best);
                                sb_put_repl(&out, repl, rq, expand, s + best, total - best);
                        }
                        sc_free(sh, s);
                        *sp = sc_take(sh, sb_finish(&out));
                        return;
                }
                sb_free(&out);
                return;
        }

        int literal = pat_literal(pat, cp->p.q);
        size_t total = strlen(s);
        size_t plen = strlen(pat);
        if (literal && plen && str_ascii(s)) {
                /* byte offsets are character boundaries: plain byte scan */
                size_t pos = 0, last = 0;
                int changed = 0;
                while (pos + plen <= total) {
                        char* nullable hit = strstr(s + pos, pat);
                        if (!hit)
                                break;
                        size_t at = (size_t)(hit - s);
                        if (!changed)
                                sb_putn(&out, s, at);
                        else
                                sb_putn(&out, s + last, at - last);
                        sb_put_repl(&out, repl, rq, expand, s + at, plen);
                        last = at + plen;
                        pos = last;
                        changed = 1;
                        if (!global)
                                break;
                }
                if (!changed) {
                        sb_free(&out);
                        return;
                }
                sb_putn(&out, s + last, total - last);
                sc_free(sh, s);
                *sp = sc_take(sh, sb_finish(&out));
                return;
        }
        if (literal && !plen) {
                sb_free(&out);
                return;
        }

        size_t nb;
        size_t* nullable bd = NULL;
        int ascii = str_ascii(s);
        if (ascii) {
                nb = total + 1;
        } else {
                bd = char_boundaries(sh, s, &nb);
                total = bd[nb - 1];
        }
        size_t ci = 0, last = 0;
        int changed = 0;
        size_t* nullable ends = NULL;
        if (literal) {
                while (ci < nb - 1) {
                        size_t i = bd ? bd[ci] : ci;
                        /* only one end can match */
                        size_t cj = bd_find(bd, nb, i + plen);
                        if (cj != SIZE_MAX && cj > ci && plen &&
                            sh_pat_match_n(cp, s + i, plen)) {
                                if (!changed)
                                        sb_putn(&out, s, i);
                                else
                                        sb_putn(&out, s + last, i - last);
                                sb_put_repl(&out, repl, rq, expand, s + i, plen);
                                last = bd ? bd[cj] : cj;
                                changed = 1;
                                ci = cj;
                                if (!global)
                                        break;
                        } else {
                                ci++;
                        }
                }
        } else {
                ends = sc_alloc(sh, nb * sizeof(size_t));
                sh_pat_longest_all(cp, s, total, bd, nb, ends);
                while (ci < nb - 1) {
                        size_t i = bd ? bd[ci] : ci;
                        size_t mcj = 0;
                        if (ends[ci] != SIZE_MAX && ends[ci] > ci)
                                mcj = ends[ci];
                        if (mcj) {
                                if (!changed)
                                        sb_putn(&out, s, i);
                                else
                                        sb_putn(&out, s + last, i - last);
                                size_t e = bd ? bd[mcj] : mcj;
                                sb_put_repl(&out, repl, rq, expand, s + i, e - i);
                                last = e;
                                changed = 1;
                                ci = mcj;
                                if (!global)
                                        break;
                        } else {
                                ci++;
                        }
                }
        }
        if (!changed) {
                sc_free(sh, ends);
                if (bd)
                        sc_free(sh, bd);
                sb_free(&out);
                return;
        }
        sb_putn(&out, s + last, total - last);
        sc_free(sh, ends);
        if (bd)
                sc_free(sh, bd);
        sc_free(sh, s);
        *sp = sc_take(sh, sb_finish(&out));
}

static char* nonnull attr_letters(var* nonnull v)
{
        char buf[16];
        var_attr_letters(v->attrs, buf, sizeof(buf));
        return xstrdup(buf);
}

/* ================= append expanded values ================= */

static void append_pval(expctx* nonnull e, pval* nonnull v, int at, int star)
{
        if ((at || star) && !e->in_dq && e->split) {
                const char* nonnull ifs = shell_ifs(e->sh);
                if (!ifs[0]) {
                        /* POSIX 888: unquoted $@/$* with null IFS keep each
                         * element separate; spaces inside them stay quoted */
                        for (size_t i = 0; i < v->n; i++) {
                                if (i > 0)
                                        xf_break(e->xf);
                                emit_res(e, v->v[i], 0);
                        }
                        return;
                }
                /* join first, then let split_one() split the whole string */
                char isep[2] = {ifs[0], 0};
                char* nonnull j = join_vals(v->v, v->n, isep);
                emit_res(e, j, 0);
                free(j);
                return;
        }
        if (at) {
                if (v->n == 0)
                        return;
                int case_del = 0;
                if (e->case_word) {
                        /* bash's W_NOSPLIT2 join uses CTLNUL for quoted
                         * empty @ elements and for unquoted positional ones
                         * when IFS starts with a non-space character */
                        if (e->in_dq) {
                                case_del = 1;
                        } else if (!v->indexed) {
                                const char* nonnull ifs = shell_ifs(e->sh);
                                case_del = ifs[0] && ifs[0] != ' ';
                        }
                }
                for (size_t i = 0; i < v->n; i++) {
                        if (i > 0)
                                xf_break(e->xf);
                        const char* nonnull val = v->v[i];
                        if (!val[0] && e->case_word) {
                                if (case_del) {
                                        xf_puts(e->xf, "\177", 0);
                                        continue;
                                }
                                xf_mark_quoted(e->xf);
                                continue;
                        }
                        emit_res(e, val, e->in_dq);
                        if (e->in_dq)
                                xf_mark_quoted(e->xf);
                }
                return;
        }
        if (star) {
                const char* nonnull ifs = shell_ifs(e->sh);
                char isep[2] = {ifs[0], 0};
                char* nonnull j = join_vals(v->v, v->n, isep);
                emit_res(e, j, e->in_dq);
                if (e->in_dq)
                        xf_mark_quoted(e->xf);
                free(j);
                return;
        }
        if (v->n == 1) {
                /* common scalar case: no join copy */
                emit_res(e, v->v[0], e->in_dq);
        } else {
                char* nonnull j = join_vals(v->v, v->n, "");
                xf_puts(e->xf, j, e->in_dq);
                free(j);
        }
        if (e->in_dq)
                xf_mark_quoted(e->xf);
}

/* ================= parameter expansion ================= */

/* fast lookup for a plain scalar $name or ${name} with no operators.
 * Special/dynamic names, arrays, namerefs and unset vars fall back to the
 * full parameter path. */
static int plain_scalar_lookup(shell* nonnull sh, const word_part* nonnull part, const char** nonnull out)
{
        const param* nonnull pp = &part->u.param;
        if (pp->op != POP_NONE || pp->has_sub || pp->length || pp->indirect)
                return 0;
        const char* nonnull name = pp->target;
        if (!name[0])
                return 0;
        unsigned char c0 = (unsigned char)name[0];
        int alpha0 = (c0 >= 'a' && c0 <= 'z') || (c0 >= 'A' && c0 <= 'Z') || c0 == '_';
        if (!alpha0)
                return 0;
        for (const char* nonnull q = name + 1; *q; q++) {
                unsigned char c = (unsigned char)*q;
                if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
                        return 0;
        }
        if (c0 == '_' && name[1] == '\0')
                return 0;
        if (c0 >= 'A' && c0 <= 'Z') {
                if (!strcmp(name, "LINENO") || !strcmp(name, "BASHOPTS") || !strcmp(name, "SHELLOPTS") ||
                    !strcmp(name, "RANDOM") || !strcmp(name, "SECONDS") || !strcmp(name, "BASH_ARGC") ||
                    !strcmp(name, "BASH_ARGV") || !strcmp(name, "SRANDOM") || !strcmp(name, "EPOCHREALTIME") ||
                    !strcmp(name, "BASH_ARGV0") || !strcmp(name, "BASH_COMMAND"))
                        return 0;
        }
        var* nullable v = var_find_raw(sh->scope, name);
        if (!v || (v->attrs & (V_NAMEREF | V_ARRAY | V_ASSOC)) || !v->value)
                return 0;
        *out = v->value;
        return 1;
}

static char* nonnull oparg_string(expctx* nonnull e, const word* nullable argword)
{
        return expand_word_to_string_ir(e->sh, argword);
}

static char* nonnull oparg_pattern(expctx* nonnull e, const word* nullable argword,
                                   unsigned char* nonnull* nonnull q)
{
        return expand_pattern_word(e->sh, argword, q);
}

/* append one character converted to upper/lower; *adv = bytes consumed */
static void append_case_char(strbuf* nonnull b, const char* nonnull p, size_t* nonnull adv, int upper)
{
        unsigned char c = (unsigned char)*p;
        if (c < 0x80) { /* ASCII: no locale calls */
                *adv = 1;
                sb_putc(b, upper ? (char)toupper(c) : (char)tolower(c));
                return;
        }
        mbstate_t st;
        memset(&st, 0, sizeof(st));
        wchar_t wc;
        size_t r = mbrtowc(&wc, p, MB_CUR_MAX, &st);
        if (r == (size_t)-1 || r == (size_t)-2 || r == 0) {
                *adv = 1;
                sb_putc(b, upper ? (char)toupper(c) : (char)tolower(c));
                return;
        }
        *adv = r;
        wchar_t nwc = upper ? towupper(wc) : towlower(wc);
        char tmp[MB_LEN_MAX * 2];
        mbstate_t ost;
        memset(&ost, 0, sizeof(ost));
        size_t w = wcrtomb(tmp, nwc, &ost);
        if (w == (size_t)-1) {
                sb_putn(b, p, r);
                return;
        }
        sb_putn(b, tmp, w);
}

static char* nonnull case_convert_str(const char* nonnull s, int upper, int all)
{
        strbuf b;
        sb_init(&b);
        const char* nonnull p = s;
        if (!all) {
                size_t used = 0;
                if (*p)
                        append_case_char(&b, p, &used, upper);
                sb_puts(&b, p + used);
                return sb_finish(&b);
        }
        while (*p) {
                const char* nonnull start = p;
                while (*p && (unsigned char)*p < 0x80) {
                        unsigned char c = (unsigned char)*p;
                        unsigned char nc = (unsigned char)(upper ? toupper(c) : tolower(c));
                        if (nc != c)
                                break;
                        p++;
                }
                if (p > start)
                        sb_putn(&b, start, (size_t)(p - start));
                if (!*p)
                        break;
                if ((unsigned char)*p < 0x80) {
                        unsigned char c = (unsigned char)*p++;
                        sb_putc(&b, (char)(upper ? toupper(c) : tolower(c)));
                } else {
                        size_t used = 0;
                        append_case_char(&b, p, &used, upper);
                        p += used;
                }
        }
        return sb_finish(&b);
}

/* $'...' style quoting for values with control characters.
 * Unlike bprintf.c:q_quote (printf %q), ESC is spelled as octal \033 here
 * and the caller decides empty-string quoting, matching bash's
 * ansic_quote() in declare -p / ${x@A} contexts. */
static char* nonnull ansi_c_quote(const char* nonnull s)
{
        strbuf b;
        sb_init(&b);
        sb_puts_ansi_c(&b, s, 0);
        return sb_finish(&b);
}

static void sb_dq_escape(strbuf* nonnull b, const char* nonnull s)
{
        for (; *s; s++) {
                if (*s == '"' || *s == '\\' || *s == '$' || *s == '`')
                        sb_putc(b, '\\');
                sb_putc(b, *s);
        }
}

/* bash sh_quote_reusable (flags=0): single quotes, or $'...' for controls */
static char* nonnull quote_reusable(const char* nonnull s)
{
        int ctrl = 0;
        for (const char* sp = s; *sp; sp++)
                if ((unsigned char)*sp < 0x20 || *sp == 0x7f) {
                        ctrl = 1;
                        break;
                }
        if (ctrl)
                return ansi_c_quote(s);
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
        return sb_finish(&qb);
}

/* bash string_var_assignment: ${v@A} for a scalar/array member value */
static char* nullable string_var_assignment(shell* sh, const char* nonnull name, var* nullable vv,
                                            const char* nullable val)
{
        char* nullable qval = val ? quote_reusable(val) : NULL;
        char* nullable al = vv ? attr_letters(vv) : NULL;
        const char* attrs = al ? al : "";
        int local = sh->function_scope && var_find_local_raw(sh->function_scope, name) == vv;
        strbuf b;
        sb_init(&b);
        if (attrs[0] && !qval)
                sb_printf(&b, "declare -%s %s", attrs, name);
        else if (attrs[0])
                sb_printf(&b, "declare -%s %s=%s", attrs, name, qval);
        else if (local && qval)
                sb_printf(&b, "declare %s=%s", name, qval);
        else if (local)
                sb_printf(&b, "declare %s", name);
        else if (qval)
                sb_printf(&b, "%s=%s", name, qval);
        else {
                free(qval);
                free(al);
                return NULL;
        }
        free(qval);
        free(al);
        return sb_finish(&b);
}

/* Render the elements of an array/assoc as quoted key/value pairs.
 *
 * Two bash formats share this core:
 * - declare -p / ${v@A} (BRACKETS=1): `([0]="a" [2]="b" )' for indexed and
 *   `([k]="v" [k2]="v2" )' for associative arrays; note the trailing space
 *   before `)' that bash's array_to_assign/assoc_to_assign emit.
 * - ${v@K} / ${v[@]@K} (BRACKETS=0): `0 "a" 2 "b"' / `k "v" k2 "v2" ';
 *   associative form keeps the trailing space, indexed/scalar form does not.
 * Only the key prefix differs (`[k]="' vs `k "'); quoting and escaping are
 * bash's ansic/double-quote form shared by both.
 *
 * Resources: appends to caller-owned B; reads VV only, no allocation except
 * the string buffer's internal growth owned by the caller. */
static void render_kv_pairs(strbuf* nonnull b, var* nonnull vv, int brackets)
{
        if (vv->attrs & V_ASSOC) {
                for (size_t i = 0; i < vv->assoc_len; i++) {
                        if (brackets)
                                sb_printf(b, "[%s]=\"", vv->assoc[i].key);
                        else
                                sb_printf(b, "%s \"", vv->assoc[i].key);
                        sb_dq_escape(b, vv->assoc[i].val);
                        sb_puts(b, "\" ");
                }
        } else if (vv->attrs & V_ARRAY) {
                var_array_iter it;
                intmax_t ai;
                char* nonnull av;
                var_array_iter_init(&it, vv);
                int first = 1;
                while (var_array_iter_next(&it, &ai, &av)) {
                        if (!first)
                                sb_putc(b, ' ');
                        first = 0;
                        if (brackets)
                                sb_printf(b, "[%jd]=\"", ai);
                        else
                                sb_printf(b, "%jd \"", ai);
                        sb_dq_escape(b, av);
                        sb_putc(b, '"');
                }
        }
}

/* array_to_assign / assoc_to_assign rendering */
static char* nonnull array_assign_value(var* nonnull vv)
{
        strbuf b;
        sb_init(&b);
        sb_putc(&b, '(');
        render_kv_pairs(&b, vv, 1);
        sb_putc(&b, ')');
        return sb_finish(&b);
}

/* key/value rendering for ${var[@]@K} */
static char* nonnull param_kv(var* nullable vv)
{
        strbuf b;
        sb_init(&b);
        if (!vv)
                return sb_finish(&b);
        if (vv->attrs & (V_ASSOC | V_ARRAY)) {
                render_kv_pairs(&b, vv, 0);
        } else if (vv->value) {
                sb_printf(&b, "0 \"");
                sb_dq_escape(&b, vv->value);
                sb_putc(&b, '"');
        }
        return sb_finish(&b);
}

/* bash prompt-string expansion, shared by PS1 and ${var@P}.  Adapted from
 * bash's decode_prompt_string() and general.c:polite_directory_format(). */
static void prompt_put_value(shell* nonnull sh, strbuf* nonnull b, const char* nullable val,
                             int protect)
{
        if (!val)
                return;
        if (!protect) {
                sb_puts(b, val);
                return;
        }
        for (const char* nonnull p = val; *p; p++) {
                if (*p == '\\' || *p == '$' || *p == '`')
                        sb_putc(b, '\\');
                sb_putc(b, *p);
        }
}

static char* nonnull prompt_dir(shell* nonnull sh, int base_only)
{
        const char* nullable pwd = var_get_str(sh->scope, "PWD");
        if (!pwd || !*pwd)
                pwd = ".";
        const char* nullable home = var_get_str(sh->scope, "HOME");
        char* nonnull name = xstrdup(pwd);
        if (base_only) {
                int is_root = !strcmp(name, "/") || !strcmp(name, "//");
                size_t hl = home ? strlen(home) : 0;
                if (!is_root && hl > 1 && !strcmp(home, pwd)) {
                        free(name);
                        return xstrdup("~");
                }
                if (!is_root && !(home && *home && !strcmp(home, pwd))) {
                        char* nullable slash = strrchr(name, '/');
                        if (slash)
                                memmove(name, slash + 1, strlen(slash + 1) + 1);
                }
                return name;
        }
        size_t hl = home ? strlen(home) : 0;
        if (hl > 1 && !strncmp(home, pwd, hl) && (!pwd[hl] || pwd[hl] == '/')) {
                const char* nonnull rest = pwd + hl;
                char* nonnull t = xmalloc(strlen(rest) + 2);
                t[0] = '~';
                strcpy(t + 1, rest);
                free(name);
                name = t;
        }
        const char* nullable trim = var_get_str(sh->scope, "PROMPT_DIRTRIM");
        if (!trim || !*trim)
                return name;
        char* nullable endp = NULL;
        long long nskip = strtoll(trim, &endp, 10);
        if (!endp || *endp || nskip <= 0)
                return name;
        size_t nlen = strlen(name);
        if (nlen == 0)
                return name;
        char* nullable nbeg = name;
        if (name[0] == '~') {
                for (nbeg = name; *nbeg; nbeg++)
                        if (*nbeg == '/') {
                                nbeg++;
                                break;
                        }
        }
        if (*nbeg == 0)
                return name;
        int ndirs = 0;
        for (char* nullable q = nbeg; *q; q++)
                if (*q == '/')
                        ndirs++;
        if (ndirs < nskip)
                return name;
        char* nullable nend = name + nlen;
        char* nullable ntail = (*nend == '/') ? nend : nend - 1;
        for (; ntail > nbeg; ntail--) {
                if (*ntail == '/')
                        nskip--;
                if (nskip == 0)
                        break;
        }
        if (ntail == nbeg)
                return name;
        if ((long)(ntail - nbeg) <= 3)
                return name;
        size_t prefix = (size_t)(nbeg - name);
        size_t taillen = strlen(ntail);
        char* nonnull out = xmalloc(prefix + 3 + taillen + 1);
        memcpy(out, name, prefix);
        memcpy(out + prefix, "...", 3);
        memcpy(out + prefix + 3, ntail, taillen + 1);
        free(name);
        return out;
}

static void prompt_version(shell* nonnull sh, strbuf* nonnull b, int full, int protect)
{
        const char* nullable v = var_get_str(sh->scope, "BASH_VERSION");
        if (!v)
                v = "5.3.0";
        size_t len = strcspn(v, "(-");
        if (!full) {
                const char* nullable dot = memchr(v, '.', len);
                if (dot) {
                        const char* nullable dot2 = memchr(dot + 1, '.', len - (size_t)(dot + 1 - v));
                        if (dot2)
                                len = (size_t)(dot2 - v);
                }
        }
        char buf[64];
        if (len >= sizeof(buf))
                len = sizeof(buf) - 1;
        memcpy(buf, v, len);
        buf[len] = '\0';
        prompt_put_value(sh, b, buf, protect);
}

static char* nonnull prompt_expand_vars(shell* nonnull sh, const char* nonnull text)
{
        if (!*text)
                return xstrdup("");
        arena local;
        arena_init(&local);
        int ok = 0;
        word* nullable w = parser_compile_string_word(&local, text, strlen(text),
                                                      sh->shopts.extglob, sh->opts.braceexpand,
                                                      WCF_HEREDOC, &ok);
        if (!ok || !w) {
                arena_destroy(&local);
                return xstrdup(text);
        }
        char* nonnull r = expand_word_to_string_ir(sh, w);
        arena_destroy(&local);
        return r;
}

static void apply_ops(expctx* nonnull e, pref* nonnull r, const param* nonnull pp, pval* nonnull v,
                      int* nonnull at, int* nonnull star, int* nonnull emitted)
{
        shell* nonnull sh = e->sh;
        param_op op = pp->op;
        if (op == POP_NONE || op == POP_NAMES_AT || op == POP_NAMES_STAR)
                return;

        if (op == POP_DEFAULT || op == POP_DEFAULT_COLON || op == POP_ASSIGN || op == POP_ASSIGN_COLON ||
            op == POP_ERROR || op == POP_ERROR_COLON || op == POP_ALT || op == POP_ALT_COLON) {
                int colon = op == POP_DEFAULT_COLON || op == POP_ASSIGN_COLON || op == POP_ERROR_COLON ||
                            op == POP_ALT_COLON;
                char which = (op == POP_DEFAULT || op == POP_DEFAULT_COLON) ? '-'
                             : (op == POP_ASSIGN || op == POP_ASSIGN_COLON) ? '='
                             : (op == POP_ERROR || op == POP_ERROR_COLON)   ? '?'
                                                                            : '+';
                const word* nullable argword = pp->u.word;
                int null = pval_null(v);
                int unset = v->n == 0;
                int test = colon ? null : unset;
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
                                }
                                if (e->in_dq)
                                        xf_mark_quoted(e->xf);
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
                                        char* nonnull w = oparg_string(e, argword);
                                        char* nonnull cv = assign_named(sh, r, w);
                                        free(w);
                                        pval_free(v);
                                        pval_push_owned(v, cv);
                                        *at = *star = 0;
                                }
                        } else { /* ? */
                        if (test) {
                                char* nonnull w = oparg_string(e, argword);
                                if (*w)
                                        sh_error(sh, 1, "%s: %s", r->name, w);
                                else
                                        sh_error(sh, 1, "%s: parameter null or not set", r->name);
                                free(w);
                        }
                }
                return;
        }

        if (op == POP_STRIP_PREFIX || op == POP_STRIP_PREFIX_LONG || op == POP_STRIP_SUFFIX ||
            op == POP_STRIP_SUFFIX_LONG) {
                unsigned char* nullable q = NULL;
                char* nonnull pat = oparg_pattern(e, pp->u.word, &q);
                int longest = op == POP_STRIP_PREFIX_LONG || op == POP_STRIP_SUFFIX_LONG;
                int is_prefix = op == POP_STRIP_PREFIX || op == POP_STRIP_PREFIX_LONG;
                sh_pat cp;
                sh_pat_init(&cp, pat, q, sh->shopts.extglob);
                for (size_t k = 0; k < v->n; k++) {
                        if (is_prefix)
                                remove_prefix(sh, &v->v[k], &cp, longest);
                        else
                                remove_suffix(sh, &v->v[k], &cp, longest);
                }
                sh_pat_free(&cp);
                free(pat);
                free(q);
                return;
        }

        if (op == POP_SUBST || op == POP_SUBST_ALL || op == POP_SUBST_PREFIX || op == POP_SUBST_SUFFIX) {
                unsigned char* nullable q = NULL;
                unsigned char* nullable rq = NULL;
                char* nonnull pat;
                char* nonnull repl;
                const param_subst* nonnull ps = pp->u.subst;
                pat = expand_pattern_word(sh, ps->pat, &q);
                repl = ps->repl ? expand_pattern_word(sh, ps->repl, &rq) : xstrdup("");
                int expand = sh->shopts.patsub_replacement;
                if (expand) {
                        char* nonnull prep = patsub_prepare_repl(repl, rq);
                        free(repl);
                        repl = prep;
                }
                int global = op == POP_SUBST_ALL;
                int mode = 0;
                if (op == POP_SUBST_PREFIX)
                        mode = 1;
                else if (op == POP_SUBST_SUFFIX)
                        mode = 2;
                sh_pat cp;
                sh_pat_init(&cp, pat, q, sh->shopts.extglob);
                for (size_t k = 0; k < v->n; k++)
                        replace_pat(sh, &v->v[k], &cp, pat, repl, expand ? NULL : rq, expand, global, mode);
                sh_pat_free(&cp);
                free(pat);
                free(q);
                free(rq);
                free(repl);
                return;
        }

        if (op == POP_SLICE) {
                /* substring: offset[:length] */
                const param_slice* nonnull sl = pp->u.slice;
                const char* nonnull offtxt = sl->off;
                const char* nullable lentxt = sl->len;
                int err = 0;
                char* nullable offexp = NULL;
                if (sl->ir_off)
                        offexp = expand_word_to_string_ir_ex(sh, sl->ir_off, 1);
                else if (expand_text_needs_pass(offtxt))
                        offexp = expand_arith_string(sh, offtxt);
                intmax_t off = arith_eval(sh, offexp ? offexp : offtxt, &err);
                free(offexp);
                if (err)
                        sh_expand_error(sh, 1, "arithmetic syntax error in substring offset: %s", offtxt);
                intmax_t llen = -1;
                int has_len = 0;
                if (lentxt) {
                        char* nullable lenexp = NULL;
                        if (sl->ir_len)
                                lenexp = expand_word_to_string_ir_ex(sh, sl->ir_len, 1);
                        else if (expand_text_needs_pass(lentxt))
                                lenexp = expand_arith_string(sh, lentxt);
                        llen = arith_eval(sh, lenexp ? lenexp : lentxt, &err);
                        free(lenexp);
                        has_len = 1;
                        if (err)
                                sh_expand_error(sh, 1, "arithmetic syntax error in substring length: %s", lentxt);
                }

                int positional = (!strcmp(r->name, "@") || !strcmp(r->name, "*")) && !r->has_sub;
                if (positional) {
                        /* list is $0 then params */
                        pval tmp = {0};
                        tmp.a = sh_scratch_arena(sh);
                        pval_push(&tmp, sh->cf.argv0 ? sh->cf.argv0 : "evil");
                        for (int k = 0; k < sh->cf.argc; k++)
                                pval_push(&tmp, sh->cf.argv[k]);
                        intmax_t len = (intmax_t)tmp.n;
                        intmax_t o = off;
                        if (o < 0)
                                o += len;
                        if (o < 0) {
                                /* before the start: empty */
                                pval_free(&tmp);
                                pval_free(v);
                                return;
                        }
                        if (has_len && llen < 0) {
                                if (o <= len) {
                                        pval_free(&tmp);
                                        sh_expand_error(sh, 1, "%jd: substring expression < 0", llen);
                                }
                                pval_free(&tmp);
                                pval_free(v);
                                return;
                        }
                        if (o > len)
                                o = len;
                        intmax_t cnt = has_len ? llen : len - o;
                        if (cnt < 0)
                                cnt = 0;
                        if (cnt > len - o)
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
                        if (has_len && llen < 0) {
                                if (o <= maxidx)
                                        sh_expand_error(sh, 1, "%jd: substring expression < 0", llen);
                                pval_free(v);
                                return;
                        }
                        size_t k0 = 0;
                        while (k0 < v->n && v->idx[k0] < o)
                                k0++;
                        intmax_t avail = (intmax_t)(v->n - k0);
                        intmax_t cnt = has_len ? llen : avail;
                        pval tmp = {0};
                        tmp.a = sh_scratch_arena(sh);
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
                        if (o < 0 || o > len) {
                                /* offset out of range: empty, even with a negative length */
                                pval_free(v);
                                return;
                        }
                        intmax_t cnt = has_len ? llen : len - o;
                        if (cnt < 0) {
                                cnt = len - o + cnt;
                                if (cnt < 0)
                                        sh_expand_error(sh, 1, "substring expression < 0");
                        }
                        if (cnt < 0)
                                cnt = 0;
                        if (cnt > len - o)
                                cnt = len - o;
                        pval tmp = {0};
                        tmp.a = sh_scratch_arena(sh);
                        for (intmax_t k = 0; k < cnt; k++)
                                pval_push(&tmp, v->v[o + k]);
                        pval_free(v);
                        *v = tmp;
                        return;
                }
                for (size_t k = 0; k < v->n; k++) {
                        char* nonnull s = v->v[k];
                        int ascii;
                        intmax_t len = (intmax_t)str_char_len_ex(s, &ascii);
                        intmax_t o = off;
                        if (o < 0)
                                o += len;
                        intmax_t cnt = has_len ? llen : len - o;
                        if (o < 0 || o > len) {
                                o = len;
                                cnt = 0;
                        } else if (cnt < 0) {
                                cnt = len - o + cnt;
                                if (cnt < 0)
                                        sh_expand_error(sh, 1, "substring expression < 0");
                        }
                        if (cnt < 0)
                                cnt = 0;
                        if (cnt > len - o)
                                cnt = len - o;
                        size_t bs = str_byte_off(s, (size_t)o, (size_t)len, ascii);
                        size_t be = str_byte_off(s, (size_t)(o + cnt), (size_t)len, ascii);
                        char* nonnull ns = xstrndup(s + bs, be - bs);
                        pval_set(v, k, ns);
                }
                return;
        }

        if (op == POP_UPPER_1 || op == POP_UPPER_ALL || op == POP_LOWER_1 || op == POP_LOWER_ALL) {
                int upper = op == POP_UPPER_1 || op == POP_UPPER_ALL;
                int all = op == POP_UPPER_ALL || op == POP_LOWER_ALL;
                const char* nonnull pat = "?";
                unsigned char* nullable q = NULL;
                char* nullable patalloc = NULL;
                if (pp->u.word) {
                        patalloc = oparg_pattern(e, pp->u.word, &q);
                        pat = patalloc;
                }
                for (size_t k = 0; k < v->n; k++) {
                        const char* nonnull s = v->v[k];
                        strbuf out;
                        sb_init(&out);
                        const char* nonnull p = s;
                        while (*p) {
                                size_t adv = char_bytes_fast(p);
                                int m = 1;
                                if (q) {
                                        char onebuf[64];
                                        char* nonnull one;
                                        if (adv < sizeof(onebuf)) {
                                                memcpy(onebuf, p, adv);
                                                onebuf[adv] = 0;
                                                one = onebuf;
                                        } else {
                                                one = xstrndup(p, adv);
                                        }
                                        m = pattern_match(sh, pat, q, one);
                                        if (one != onebuf)
                                                free(one);
                                }
                                if (m) {
                                        size_t used = 0;
                                        append_case_char(&out, p, &used, upper);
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

        if (op == POP_AT_TRANSFORM) {
                char t = (char)pp->at_char;
                int is_at = *at != 0;
                int is_star = *star != 0;
                int positional = !r->has_sub && (!strcmp(r->name, "@") || !strcmp(r->name, "*"));
                if (positional && (t == 'A' || t == 'K' || t == 'k')) {
                        pval_free(v);
                        if (t == 'A') {
                                strbuf b;
                                sb_init(&b);
                                if (sh->cf.argc > 0) {
                                        sb_puts(&b, "set --");
                                        for (int i = 0; i < sh->cf.argc; i++) {
                                                char* nonnull q = quote_reusable(sh->cf.argv[i]);
                                                sb_putc(&b, ' ');
                                                sb_puts(&b, q);
                                                free(q);
                                        }
                                }
                                if (e->in_dq && is_at && sh->cf.argc > 0) {
                                        pval_push(v, "set");
                                        pval_push(v, "--");
                                        for (int i = 0; i < sh->cf.argc; i++) {
                                                char* nonnull q = quote_reusable(sh->cf.argv[i]);
                                                pval_push_owned(v, q);
                                        }
                                        sb_free(&b);
                                        *at = 1;
                                        *star = 0;
                                } else {
                                        pval_push_owned(v, sb_finish(&b));
                                }
                                return;
                        }
                        for (int i = 0; i < sh->cf.argc; i++) {
                                char* nonnull q = quote_reusable(sh->cf.argv[i]);
                                pval_push_owned(v, q);
                        }
                        *at = is_at;
                        *star = is_star;
                        return;
                }
                var* nullable vv = var_find(sh->scope, r->name);
                int arr_all = r->has_sub && (!strcmp(r->sub, "@") || !strcmp(r->sub, "*")) && vv &&
                              (vv->attrs & (V_ARRAY | V_ASSOC));
                if (t == 'a') {
                        if (arr_all) {
                                size_t cnt = (vv->attrs & V_ASSOC) ? vv->assoc_len
                                                                   : var_array_count(vv);
                                char* nonnull res = attr_letters(vv);
                                pval_free(v);
                                for (size_t k = 0; k < cnt; k++)
                                        pval_push_owned(v, xstrdup(res));
                                free(res);
                                return;
                        }
                        char* nonnull res = vv ? attr_letters(vv) : xstrdup("");
                        pval_free(v);
                        pval_push_owned(v, res);
                        return;
                }
                if (t == 'K' || t == 'k') {
                        if (arr_all) {
                                pval_free(v);
                                if (t == 'K') {
                                        pval_push_owned(v, param_kv(vv));
                                } else if (vv->attrs & V_ASSOC) {
                                        for (size_t k = 0; k < vv->assoc_len; k++) {
                                                pval_push(v, vv->assoc[k].key);
                                                pval_push(v, vv->assoc[k].val);
                                        }
                                } else {
                                        var_array_iter it;
                                        intmax_t ai;
                                        char* nonnull av;
                                        var_array_iter_init(&it, vv);
                                        while (var_array_iter_next(&it, &ai, &av)) {
                                                char ibuf[32];
                                                itoa_buf(ibuf, ai);
                                                pval_push(v, ibuf);
                                                pval_push(v, av);
                                        }
                                }
                                return;
                        }
                        const char* nullable val = v->n ? v->v[0] : NULL;
                        char* nonnull res = val ? quote_reusable(val) : xstrdup("");
                        pval_free(v);
                        pval_push_owned(v, res);
                        *at = *star = 0;
                        return;
                }
                if (t == 'A') {
                        if (arr_all) {
                                char* nonnull attrs = attr_letters(vv);
                                char* nonnull val = array_assign_value(vv);
                                const char* nonnull vname = vv->name ? vv->name : r->name;
                                if (e->in_dq && is_at) {
                                        pval_free(v);
                                        pval_push(v, "declare");
                                        strbuf ab;
                                        sb_init(&ab);
                                        sb_printf(&ab, "-%s", attrs);
                                        pval_push_owned(v, sb_finish(&ab));
                                        strbuf vb;
                                        sb_init(&vb);
                                        sb_printf(&vb, "%s=%s", vname, val);
                                        pval_push_owned(v, sb_finish(&vb));
                                        *at = 1;
                                        *star = 0;
                                } else {
                                        strbuf b;
                                        sb_init(&b);
                                        sb_printf(&b, "declare -%s %s=%s", attrs, vname, val);
                                        pval_free(v);
                                        pval_push_owned(v, sb_finish(&b));
                                }
                                free(attrs);
                                free(val);
                                return;
                        }
                        const char* nullable val = v->n ? v->v[0] : NULL;
                        char* nullable res =
                            string_var_assignment(sh, vv ? vv->name : r->name, vv, val);
                        pval_free(v);
                        pval_push_owned(v, res ? res : xstrdup(""));
                        *at = *star = 0;
                        return;
                }
                if (t == 'P') {
                        char* nonnull res = sh_prompt_expand(sh, vv && vv->value ? vv->value : "");
                        pval_free(v);
                        pval_push_owned(v, res);
                        return;
                }
                /* an invalid transform only errors when the parameter has a
                 * value (bash: `${unset@Z}` is silently empty) */
                if (v->n > 0 && !strchr("QEUuL", t)) {
                        strbuf b;
                        sb_init(&b);
                        if (pp->indirect)
                                sb_putc(&b, '!');
                        const char* nonnull nm = pp->target;
                        sb_puts(&b, nm);
                        if (pp->has_sub) {
                                sb_putc(&b, '[');
                                sb_puts(&b, nm + strlen(nm) + 1);
                                sb_putc(&b, ']');
                        }
                        sb_puts(&b, "@");
                        sb_putc(&b, t);
                        char* nonnull bad = sb_finish(&b);
                        sh_expand_error(sh, 1, "bad substitution: ${%s}", bad);
                        free(bad);
                }
                for (size_t k = 0; k < v->n; k++) {
                        char* nonnull s = v->v[k];
                        char* nullable ns = NULL;
                        switch (t) {
                        case 'Q': {
                                int ctrl = 0;
                                for (const char* nonnull sp = s; *sp; sp++)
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
                                for (const char* nonnull sp = s; *sp; sp++) {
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

/* expand a compiled ${...} part: the argument word comes from the IR */
/* set -u: error on unset parameter unless an operator supplies a default */
static void check_nounset(expctx* nonnull e, const char* nonnull name, param_op op,
                          pval* nonnull v, int at, int star)
{
        if (!e->sh->opts.nounset || v->n > 0 || at || star)
                return;
        if (op == POP_DEFAULT || op == POP_DEFAULT_COLON || op == POP_ASSIGN || op == POP_ASSIGN_COLON ||
            op == POP_ALT || op == POP_ALT_COLON || op == POP_ERROR_COLON)
                return;
        sh_error(e->sh, 1, "%s: unbound variable", name);
}

static int expand_ref(expctx* nonnull e, pref* nonnull r, pval* nonnull v,
                      int* nonnull at, int* nonnull star)
{
        shell* nonnull sh = e->sh;
        *at = *star = 0;
        memset(v, 0, sizeof(*v));
        v->a = sh_scratch_arena(sh);
        char* nullable indirect_name = NULL;

        if (r->indirect) {
                if (r->has_sub && (!strcmp(r->sub, "@") || !strcmp(r->sub, "*"))) {
                        var* nullable av = var_find(sh->scope, r->name);
                        pval keys = {0};
                        keys.a = sh_scratch_arena(sh);
                        if (av) {
                                if (av->attrs & V_ASSOC) {
                                        for (size_t k = 0; k < av->assoc_len; k++)
                                                pval_push(&keys, av->assoc[k].key);
                                } else if (av->attrs & V_ARRAY) {
                                        var_array_iter it;
                                        intmax_t ai;
                                        char* nonnull el;
                                        var_array_iter_init(&it, av);
                                        while (var_array_iter_next(&it, &ai, &el)) {
                                                char buf[24];
                                                itoa_buf(buf, ai);
                                                pval_push_idx(&keys, buf, ai);
                                        }
                                } else if (av->value) {
                                        /* scalar counts as a one-element array */
                                        pval_push(&keys, "0");
                                }
                        }
                        *at = !strcmp(r->sub, "@");
                        *star = !*at;
                        append_pval(e, &keys, *at, *star);
                        pval_free(&keys);
                        return 1;
                }
                if (r->op == POP_NAMES_AT || r->op == POP_NAMES_STAR) {
                        pval names = {0};
                        names.a = sh_scratch_arena(sh);
                        collect_prefix_names(sh, r->name, &names);
                        *at = r->op == POP_NAMES_AT;
                        *star = !*at;
                        append_pval(e, &names, *at, *star);
                        pval_free(&names);
                        return 1;
                }
                /* ${!ref} on a nameref yields the final referenced name */
                var* nullable rawv = var_find_raw(sh->scope, r->name);
                if (rawv && (rawv->attrs & V_NAMEREF) && !r->has_sub) {
                        pval nv = {0};
                        nv.a = sh_scratch_arena(sh);
                        pval_push_owned(&nv, var_nameref_target(sh->scope, r->name));
                        append_pval(e, &nv, 0, 0);
                        pval_free(&nv);
                        return 1;
                }
                /* indirect: value of name is the real name */
                int a0, s0;
                pval tmp = get_named(sh, r->name, r->has_sub ? r->sub : NULL, 0, &a0, &s0);
                if (tmp.n > 0 && tmp.v[0][0])
                        indirect_name = xstrdup(tmp.v[0]);
                pval_free(&tmp);
                /* the inner subscript was consumed by the indirection */
                r->has_sub = 0;
                r->sub[0] = 0;
                if (!indirect_name) {
                        /* unset target: a command error (bash) */
                        sh_expand_error(sh, 1, "%s: invalid indirect expansion", r->name);
                }
                /* ${!ref} where the value is name[sub] */
                if (!r->has_sub) {
                        char* nullable br = strchr(indirect_name, '[');
                        char* nullable rb = br ? strrchr(br, ']') : NULL;
                        if (br && rb) {
                                *rb = 0;
                                snprintf(r->sub, sizeof(r->sub), "%s", br + 1);
                                *br = 0;
                                r->has_sub = 1;
                        }
                }
                /* a name with spaces, slashes, ... is an error (bash) */
                if (strspn(indirect_name,
                           "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
                           "0123456789_@*#?$!-") != strlen(indirect_name))
                        sh_expand_error(sh, 1, "%s: invalid variable name", indirect_name);
        }

        const char* nullable name = indirect_name ? indirect_name : r->name;
        *v = get_named(sh, name, r->has_sub ? r->sub : NULL, r->length, at, star);
        check_nounset(e, name, r->op, v, *at, *star);

        if (r->length) {
                char lbuf[24];
                intmax_t num = (*at || *star) ? (intmax_t)v->n
                                              : (intmax_t)str_char_len(v->n ? v->v[0] : "");
                itoa_buf(lbuf, num);
                emit_res(e, lbuf, e->in_dq);
                if (e->in_dq)
                        xf_mark_quoted(e->xf);
                pval_free(v);
                free(indirect_name);
                return 1;
        }

        /* operators need the original name for assignment side effects */
        if (indirect_name)
                snprintf(r->name, sizeof(r->name), "%s", indirect_name);
        free(indirect_name);
        return 0;
}

static void copy_into(char* nonnull dst, size_t cap, const char* nonnull src)
{
        size_t l = strlen(src);
        if (l >= cap)
                l = cap - 1;
        memcpy(dst, src, l);
        dst[l] = 0;
}

static void expand_param_part(expctx* nonnull e, const word_part* nonnull part)
{
        const param* nonnull pp = &part->u.param;
        if (pp->op == POP_BAD)
                sh_expand_error(e->sh, 1, "bad substitution: ${%s}", pp->target);
        const char* nonnull name = pp->target;
        if (!name[0])
                sh_expand_error(e->sh, 1, "bad substitution: ${%s}", name);
        const char* nullable sub = pp->has_sub ? name + strlen(name) + 1 : NULL;
        const char* nullable sval = NULL;
        if (plain_scalar_lookup(e->sh, part, &sval)) {
                emit_res(e, sval, e->in_dq);
                if (e->in_dq)
                        xf_mark_quoted(e->xf);
                return;
        }
        pref r;
        memset(&r, 0, sizeof(r));
        r.op = pp->op;
        copy_into(r.name, sizeof(r.name), name);
        if (sub) {
                copy_into(r.sub, sizeof(r.sub), sub);
                r.has_sub = 1;
        }
        r.length = (int)pp->length;
        r.indirect = (int)pp->indirect;

        int at = 0, star = 0;
        pval v = {0};
        v.a = sh_scratch_arena(e->sh);
        if (expand_ref(e, &r, &v, &at, &star))
                return;
        int emitted = 0;
        apply_ops(e, &r, pp, &v, &at, &star, &emitted);
        if (!emitted)
                append_pval(e, &v, at, star);
        pval_free(&v);
}

/* ================= dollar expansions ================= */

static void expand_arith_part(expctx* nonnull e, const word_part* nonnull part)
{
        shell* nonnull sh = e->sh;
        char* nonnull exp;
        if (part->u.arith.ir) {
                exp = expand_word_to_string_ir_ex(sh, part->u.arith.ir, 1);
        } else {
                char* nonnull raw = xstrndup(part->u.arith.text, part->u.arith.len);
                if (expand_text_needs_pass(raw)) {
                        exp = expand_arith_string(sh, raw);
                        free(raw);
                } else {
                        exp = raw; /* nothing to expand: use as-is */
                }
        }
        int err = 0;
        intmax_t val = arith_eval(sh, exp, &err);
        if (err == 3)
                sh_expand_error(sh, 1, "attempted assignment to non-variable: %s", exp);
        if (err == 4) { /* readonly: message already printed */
                free(exp);
                sh_throw(sh, EXN_ARITH, 1, 0);
        }
        if (err)
                sh_arith_error(sh, "%s: %s", arith_err_text(err), exp);
        free(exp);
        char sbuf[24];
        itoa_buf(sbuf, val);
        emit_res(e, sbuf, e->in_dq);
        if (e->in_dq)
                xf_mark_quoted(e->xf);
}

/* ================= splitting / globbing ================= */

static int ifs_is_ws(char c)
{
        return c == ' ' || c == '\t' || c == '\n';
}

static void emit_slice(shell* nonnull sh, arena* nullable da, const xfield* nonnull f, size_t off, size_t n,
                       int has_quoted, int has_glob, int do_glob, strvec* nonnull out)
{
        if (do_glob && has_glob && !sh->opts.noglob) {
                xfield view = {0};
                view.s = f->s ? f->s + off : NULL;
                view.q = f->q ? f->q + off : NULL;
                view.len = n;
                view.has_quoted = has_quoted;
                view.has_glob = 1;
                glob_field(sh, da, &view, out);
                return;
        }
        sv_push(out, out_strndup(da, f->s ? f->s + off : "", n));
}

static inline int split_is_sep(const xfield* nonnull f, size_t i, const char* nonnull ifs,
                               const unsigned char* nullable ifs_tbl)
{
        if (f->q[i] != 0)
                return 0;
        unsigned char c = (unsigned char)f->s[i];
        if (!c)
                return 0;
        return ifs_tbl ? ifs_tbl[c] != 0 : (c == ' ' || c == '\t' || c == '\n');
        (void)ifs;
}

static void split_one(shell* nonnull sh, arena* nullable da, const xfield* nonnull f, int do_glob,
                      const char* nonnull ifs, const unsigned char* nullable ifs_tbl, strvec* nonnull out)
{
        const char* nonnull s = f->s;
        size_t len = f->len;
        size_t pos = 0;
        int emitted = 0;

        /* leading unquoted IFS whitespace never creates a field */
        while (pos < len && split_is_sep(f, pos, ifs, ifs_tbl) && ifs_is_ws(s[pos]))
                pos++;
        while (pos < len) {
                size_t start = pos;
                int tok_quoted = 0;
                int tok_glob = 0;
                while (pos < len && !split_is_sep(f, pos, ifs, ifs_tbl)) {
                        if (f->q[pos] == 1)
                                tok_quoted = 1;
                        else if (glob_candidate_char((unsigned char)s[pos]))
                                tok_glob = 1;
                        pos++;
                }
                if (pos > start) {
                        emit_slice(sh, da, f, start, pos - start, tok_quoted, tok_glob, do_glob, out);
                        emitted = 1;
                } else if (pos < len && !ifs_is_ws(s[pos])) {
                        /* empty field between two non-whitespace IFS delimiters */
                        emit_slice(sh, da, f, pos, 0, 0, 0, do_glob, out);
                        emitted = 1;
                }
                if (pos >= len)
                        break;
                int whitesep = ifs_is_ws(s[pos]);
                pos++; /* consume the delimiter that ended the token */
                if (whitesep) {
                        while (pos < len && split_is_sep(f, pos, ifs, ifs_tbl) && ifs_is_ws(s[pos]))
                                pos++;
                        if (pos < len && split_is_sep(f, pos, ifs, ifs_tbl) && !ifs_is_ws(s[pos])) {
                                pos++;
                                while (pos < len && split_is_sep(f, pos, ifs, ifs_tbl) && ifs_is_ws(s[pos]))
                                        pos++;
                        }
                } else {
                        while (pos < len && split_is_sep(f, pos, ifs, ifs_tbl) && ifs_is_ws(s[pos]))
                                pos++;
                }
        }
        if (!emitted && len == 0 && f->has_quoted)
                emit_slice(sh, da, f, 0, 0, 0, 0, do_glob, out);
        (void)ifs;
}

/* is the '[' at open a complete POSIX bracket expression? an unmatched '['
 * is a literal, and treating it as a pattern makes glob() scan the cwd. */
static int bracket_expr_closed(xfield* nonnull f, size_t open)
{
        size_t i = open + 1;
        if (i < f->len && f->q[i] != 1 && (f->s[i] == '!' || f->s[i] == '^'))
                i++;
        if (i < f->len && f->q[i] != 1 && f->s[i] == ']')
                i++; /* a leading ']' is literal */
        for (; i < f->len; i++) {
                if (f->q[i] == 1)
                        continue;
                if (f->s[i] == '[' && i + 1 < f->len &&
                    (f->s[i + 1] == ':' || f->s[i + 1] == '.' || f->s[i + 1] == '=')) {
                        char kind = f->s[i + 1];
                        size_t j = i + 2;
                        for (; j + 1 < f->len; j++)
                                if (f->s[j] == kind && f->s[j + 1] == ']')
                                        break;
                        if (j + 1 < f->len) {
                                i = j + 1;
                                continue;
                        }
                }
                if (f->s[i] == ']')
                        return 1;
        }
        return 0;
}

static int has_glob_chars(xfield* nonnull f)
{
        for (size_t i = 0; i < f->len; i++) {
                if (f->q[i] == 1)
                        continue;
                if (f->s[i] == '*' || f->s[i] == '?')
                        return 1;
                if (f->s[i] == '[' && bracket_expr_closed(f, i))
                        return 1;
        }
        return 0;
}

/* delivery arena: NULL means the caller owns heap strings */
static char* nonnull out_strdup(arena* nullable a, const char* nonnull s)
{
        return a ? arena_strdup(a, s) : xstrdup(s);
}

static char* nonnull out_strndup(arena* nullable a, const char* nonnull s, size_t n)
{
        return a ? arena_strndup(a, s, n) : xstrndup(s, n);
}

static void out_strfree(arena* nullable a, void* nullable p)
{
        if (!a)
                free(p);
}

static char* nonnull field_literal(arena* nullable a, xfield* nonnull f)
{
        return out_strndup(a, f->s ? f->s : "", f->len);
}

static char* nonnull make_glob_pattern(arena* nullable a, xfield* nonnull f)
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
        char* nonnull r = a ? arena_strndup(a, b.s ? b.s : "", b.len) : sb_finish(&b);
        sb_free(&b);
        return r;
}

static int field_has_extglob(const xfield* nonnull f)
{
        for (size_t i = 0; i + 1 < f->len; i++)
                if (f->q[i] != 1 && strchr("?*+@!", f->s[i]) && f->q[i + 1] != 1 &&
                    f->s[i + 1] == '(')
                        return 1;
        return 0;
}

/* GLOBIGNORE: colon-separated pattern list. A non-empty value turns on dot
 * matching, like bash. */
static int globignore_set(shell* nonnull sh)
{
        const char* nullable gi = var_get_str(sh->scope, "GLOBIGNORE");
        return gi && *gi;
}

static int globignore_flags(shell* nonnull sh)
{
        int flags = FNM_PATHNAME;
#ifdef FNM_EXTMATCH
        flags |= FNM_EXTMATCH;
#endif
#ifdef FNM_CASEFOLD
        if (sh->shopts.nocaseglob)
                flags |= FNM_CASEFOLD;
#endif
        return flags;
}

static char* nonnull* nonnull globignore_parse(const char* nonnull gi, size_t* nonnull n_out)
{
        size_t cap = 8, n = 0;
        char** nonnull pats = xmalloc(cap * sizeof(char*));
        const char* cur = gi;
        while (*cur) {
                const char* p = cur;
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
                if (p > cur) {
                        if (n == cap) {
                                cap *= 2;
                                pats = xrealloc(pats, cap * sizeof(char*));
                        }
                        pats[n++] = xstrndup(cur, (size_t)(p - cur));
                }
                if (!*p)
                        break;
                cur = p + 1;
        }
        *n_out = n;
        return pats;
}

static void globignore_free(char* nonnull* nonnull pats, size_t n)
{
        for (size_t i = 0; i < n; i++)
                free(pats[i]);
        free(pats);
}

static int globignore_match_pats(const char* nonnull name, char* nonnull* nonnull pats, size_t n, int flags)
{
        for (size_t i = 0; i < n; i++)
                if (fnmatch(pats[i], name, flags) == 0)
                        return 1;
        return 0;
}

/* 0 = drop this match */
static int globignore_ok(const char* nonnull name, char* nonnull* nonnull pats, size_t n, int flags)
{
        const char* nullable slash = strrchr(name, '/');
        const char* nonnull base = (slash && slash[1]) ? slash + 1 : name;
        if (base[0] == '.' && (base[1] == 0 || (base[1] == '.' && base[2] == 0)))
                return 0;
        return !globignore_match_pats(name, pats, n, flags);
}

/* drop ignored matches in out[from..] */
static void globignore_filter(shell* nonnull sh, arena* nullable a, strvec* nonnull out, size_t from)
{
        const char* nullable gi = var_get_str(sh->scope, "GLOBIGNORE");
        if (!gi || !*gi)
                return;
        size_t np;
        char** nonnull pats = globignore_parse(gi, &np);
        int flags = globignore_flags(sh);
        size_t w = from;
        for (size_t i = from; i < out->len; i++) {
                if (globignore_ok(out->v[i], pats, np, flags))
                        out->v[w++] = out->v[i];
                else
                        out_strfree(a, out->v[i]);
        }
        globignore_free(pats, np);
        out->len = w;
        if (out->v)
                out->v[w] = NULL;
}

static int glob_dir_entry_ok(shell* nonnull sh, const char* nonnull nm)
{
        if (!strcmp(nm, ".") || !strcmp(nm, ".."))
                return 0;
        if (nm[0] == '.' && !sh->shopts.dotglob && !globignore_set(sh))
                return 0;
        return 1;
}

/* path in DIR for entry NM ("/x" for the root) */
static char* nonnull glob_join(arena* nullable a, const char* nonnull dir, const char* nonnull nm, int slash)
{
        size_t dl = strlen(dir), nl = strlen(nm);
        int sep = *dir && strcmp(dir, "/") != 0;
        size_t len = dl + (sep ? 1 : 0) + nl + (slash ? 1 : 0);
        char* nonnull r = a ? arena_alloc(a, len + 1) : xmalloc(len + 1);
        size_t k = 0;
        if (*dir) {
                memcpy(r, dir, dl);
                k = dl;
                if (sep)
                        r[k++] = '/';
        }
        memcpy(r + k, nm, nl);
        k += nl;
        if (slash)
                r[k++] = '/';
        r[k] = '\0';
        return r;
}

/* recurse into real (non-symlink) directories */
static int glob_recurse_ok(const char* nonnull path)
{
        struct stat st;
        if (lstat(path, &st) != 0 || S_ISLNK(st.st_mode))
                return 0;
        return S_ISDIR(st.st_mode);
}

/* Visit every entry of DIR accepted by the glob walker.
 *
 * bash's globbing scans a directory with readdir and skips the dot entries
 * (bash glob.c: glob_dirscan / glob_vector); the recursive `**' forms
 * below share that loop and differ only in what they do with each accepted
 * entry (emit it, descend into it, or both).  VISIT receives the entry NAME
 * and its joined FULL path and calls back into the matching walker when
 * needed.  The depth limit (32, same guard as bash's globstar recursion)
 * is checked here and by each walker.
 *
 * Resources: TA is xf_arena(sh) when an output arena exists; otherwise the
 * joined path is heap-allocated for the duration of VISIT and freed right
 * after.  FULL must not escape VISIT.  DIR is closed before return. */
typedef void (*globstar_visit_fn)(shell* nonnull sh, arena* nullable a, const char* nonnull dir,
                                  const char* nonnull name, const char* nonnull full, int depth,
                                  void* nullable ctx);

static void globstar_all(shell* nonnull sh, arena* nullable a, const char* nonnull dir,
                         strvec* nonnull out, int depth, int include_self);
static void globstar_walk(shell* nonnull sh, arena* nullable a, const char* nonnull dir,
                          const char* nonnull rest, const unsigned char* nonnull rq,
                          strvec* nonnull out, int depth);
static void globstar_dirs(shell* nonnull sh, arena* nullable a, const char* nonnull dir,
                          strvec* nonnull out, int depth);

static void globstar_scan(shell* nonnull sh, arena* nullable a, const char* nonnull dir,
                          int depth, globstar_visit_fn nonnull visit, void* nullable ctx)
{
        if (depth > 32)
                return;
        DIR* nullable d = opendir(*dir ? dir : ".");
        if (!d)
                return;
        arena* nullable ta = a ? xf_arena(sh) : NULL;
        struct dirent* nullable de;
        while ((de = readdir(d))) {
                if (!glob_dir_entry_ok(sh, de->d_name))
                        continue;
                char* nonnull full = glob_join(ta, dir, de->d_name, 0);
                visit(sh, a, dir, de->d_name, full, depth, ctx);
                out_strfree(ta, full);
        }
        closedir(d);
}

/* ** as the last component: DIR itself (as DIR/) and everything below */
static void globstar_visit_all(shell* nonnull sh, arena* nullable a, const char* nonnull dir,
                               const char* nonnull name, const char* nonnull full, int depth,
                               void* nullable ctx)
{
        (void)dir;
        (void)name;
        strvec* nonnull out = ctx;
        sv_push_owned(out, out_strdup(a, full));
        if (glob_recurse_ok(full))
                globstar_all(sh, a, full, out, depth + 1, 0);
}

static void globstar_all(shell* nonnull sh, arena* nullable a, const char* nonnull dir,
                         strvec* nonnull out, int depth, int include_self)
{
        if (depth > 32)
                return;
        if (include_self && *dir) {
                size_t dl = strlen(dir);
                int sep = strcmp(dir, "/") != 0;
                size_t len = dl + (sep ? 1 : 0);
                char* nonnull r = a ? arena_alloc(a, len + 1) : xmalloc(len + 1);
                memcpy(r, dir, dl);
                if (sep)
                        r[dl] = '/';
                r[len] = '\0';
                sv_push_owned(out, r);
        }
        globstar_scan(sh, a, dir, depth, globstar_visit_all, out);
}

/* ** followed by more pattern: try the rest here and in every subdir */
typedef struct globstar_walk_ctx {
        const char* nonnull rest;
        const unsigned char* nonnull rq;
        strvec* nonnull out;
} globstar_walk_ctx;

static void globstar_visit_walk(shell* nonnull sh, arena* nullable a, const char* nonnull dir,
                                const char* nonnull name, const char* nonnull full, int depth,
                                void* nullable ctx)
{
        (void)dir;
        (void)name;
        globstar_walk_ctx* nonnull wc = ctx;
        if (glob_recurse_ok(full))
                globstar_walk(sh, a, full, wc->rest, wc->rq, wc->out, depth + 1);
}

static void globstar_walk(shell* nonnull sh, arena* nullable a, const char* nonnull dir,
                          const char* nonnull rest, const unsigned char* nonnull rq,
                          strvec* nonnull out, int depth)
{
        if (depth > 32)
                return;
        glob_walk(sh, a, rest, rq, dir, out, depth + 1);
        globstar_walk_ctx wc = {.rest = rest, .rq = rq, .out = out};
        globstar_scan(sh, a, dir, depth, globstar_visit_walk, &wc);
}

/* recursive ** with a trailing slash: every directory below DIR */
static void globstar_visit_dirs(shell* nonnull sh, arena* nullable a, const char* nonnull dir,
                                const char* nonnull name, const char* nonnull full, int depth,
                                void* nullable ctx)
{
        strvec* nonnull out = ctx;
        struct stat st;
        /* symlinked directories are listed but not entered */
        if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)) {
                char* nonnull sl = glob_join(a, dir, name, 1);
                sv_push_owned(out, sl);
                if (glob_recurse_ok(full))
                        globstar_dirs(sh, a, full, out, depth + 1);
        }
}

static void globstar_dirs(shell* nonnull sh, arena* nullable a, const char* nonnull dir,
                          strvec* nonnull out, int depth)
{
        if (depth > 32)
                return;
        globstar_scan(sh, a, dir, depth, globstar_visit_dirs, out);
}

static void glob_walk(shell* nonnull sh, arena* nullable a, const char* nullable pat,
                      const unsigned char* nonnull q, const char* nonnull dir, strvec* nonnull out, int depth)
{
        if (!pat || depth > 32)
                return;
        arena* nullable ta = a ? xf_arena(sh) : NULL;
        const char* nullable slash = strchr(pat, '/');
        size_t clen = slash ? (size_t)(slash - pat) : strlen(pat);
        if (clen == 0) {
                if (slash) {
                        const char* nonnull nextdir = (*dir == 0 && slash == pat) ? "/" : dir;
                        glob_walk(sh, a, slash + 1, q + 1, nextdir, out, depth + 1);
                }
                return;
        }
        if (clen == 2 && sh->shopts.globstar && !strncmp(pat, "**", 2) && !q[0] && !q[1]) {
                /* recursive ** component */
                if (!slash) {
                        globstar_all(sh, a, dir, out, depth, 1);
                } else if (slash[1] == 0) {
                        globstar_dirs(sh, a, dir, out, depth);
                } else {
                        globstar_walk(sh, a, dir, slash + 1, q + clen + 1, out, depth);
                }
                return;
        }
        const char* nullable rest = slash ? slash + 1 : NULL;
        char* nonnull comp = out_strndup(ta, pat, clen);
        /* literal components need no directory scan */
        int magic = 0;
        for (size_t i = 0; i < clen; i++)
                if (!q[i] && (pat[i] == '*' || pat[i] == '?' || pat[i] == '[')) {
                        magic = 1;
                        break;
                }
        if (sh->shopts.extglob && !magic) {
                for (size_t i = 0; i + 1 < clen; i++)
                        if (!q[i] && !q[i + 1] && strchr("@+!?", pat[i]) && pat[i + 1] == '(') {
                                magic = 1;
                                break;
                        }
        }
        if (!magic) {
                char* nonnull full = glob_join(ta, dir, comp, 0);
                int ok;
                if (rest) {
                        struct stat st;
                        ok = stat(full, &st) == 0 && S_ISDIR(st.st_mode);
                        if (ok)
                                glob_walk(sh, a, rest, q + clen + 1, full, out, depth + 1);
                } else {
                        struct stat st;
                        ok = lstat(full, &st) == 0;
                        if (ok && sh->shopts.globskipdots &&
                            (strcmp(comp, ".") == 0 || strcmp(comp, "..") == 0))
                                ok = 0;
                        if (ok)
                                sv_push_owned(out, out_strdup(a, full));
                }
                out_strfree(ta, full);
                out_strfree(ta, comp);
                return;
        }
        unsigned char* nonnull cq = ta ? arena_alloc(ta, clen + 1) : xmalloc(clen + 1);
        memcpy(cq, q, clen);
        cq[clen] = 0;
        sh_pat cp;
        sh_pat_init(&cp, comp, cq, sh->shopts.extglob);
        sh_pat cp_lc;
        char* nullable lc = NULL;
        int use_lc = sh->shopts.nocaseglob && magic;
        if (use_lc) {
                lc = out_strdup(ta, comp);
                for (char* nonnull z = lc; *z; z++)
                        *z = (char)tolower((unsigned char)*z);
                sh_pat_init(&cp_lc, lc, cq, sh->shopts.extglob);
        }

        DIR* nullable d = opendir(*dir ? dir : ".");
        if (!d) {
                if (use_lc) {
                        sh_pat_free(&cp_lc);
                        out_strfree(ta, lc);
                }
                sh_pat_free(&cp);
                out_strfree(ta, comp);
                out_strfree(ta, cq);
                return;
        }
        struct dirent* nullable de;
        while ((de = readdir(d))) {
                const char* nonnull nm = de->d_name;
                if (!strcmp(nm, ".") || !strcmp(nm, "..")) {
                        /* . and .. match only patterns that can begin with a
                         * literal dot, and never with globskipdots (bash) */
                        int allow = !sh->shopts.globskipdots &&
                                    (comp[0] == '.' ||
                                     (strchr("?*+@!", comp[0]) && strchr(comp, '.')));
                        if (!allow)
                                continue;
                } else if (nm[0] == '.' && comp[0] != '.' && !sh->shopts.dotglob &&
                           !globignore_set(sh)) {
                        continue;
                }
                /* nocaseglob only affects components with pattern magic:
                 * literal components are used verbatim (bash/glibc) */
                int m;
                if (use_lc) {
                        char* nonnull ln = out_strdup(ta, nm);
                        for (char* nonnull z = ln; *z; z++)
                                *z = (char)tolower((unsigned char)*z);
                        m = sh_pat_match(&cp_lc, ln);
                        out_strfree(ta, ln);
                } else {
                        m = sh_pat_match(&cp, nm);
                }
                if (!m)
                        continue;
                char* nonnull full = glob_join(ta, dir, nm, 0);
                if (rest) {
                        struct stat st;
                        if (stat(full, &st) == 0 && S_ISDIR(st.st_mode))
                                glob_walk(sh, a, rest, q + clen + 1, full, out, depth + 1);
                        out_strfree(ta, full);
                } else {
                        sv_push_owned(out, out_strdup(a, full));
                        out_strfree(ta, full);
                }
        }
        closedir(d);
        if (use_lc) {
                sh_pat_free(&cp_lc);
                out_strfree(ta, lc);
        }
        sh_pat_free(&cp);
        out_strfree(ta, comp);
        out_strfree(ta, cq);
}

static void glob_failed(shell* nonnull sh, arena* nullable a, const char* nonnull pat,
                        xfield* nonnull f, strvec* nonnull out)
{
        if (sh->shopts.failglob) {
                warnx_("no match: %s", pat);
                sh_throw(sh, EXN_EXPAND, 1, 0);
        } else if (sh->shopts.nullglob) {
                /* nothing */
        } else {
                sv_push_owned(out, field_literal(a, f));
        }
}

static void glob_field(shell* nonnull sh, arena* nullable a, xfield* nonnull f, strvec* nonnull out)
{
        if (sh->opts.noglob || f->len == 0 || !f->has_glob) {
                sv_push(out, field_literal(a, f));
                return;
        }
        int need_walk = (sh->shopts.extglob && field_has_extglob(f)) ||
                        sh->shopts.nocaseglob || sh->shopts.globstar;
#ifndef GLOB_PERIOD
        if (sh->shopts.dotglob || globignore_set(sh))
                need_walk = 1;
#endif
        if (need_walk) {
                /* the walker only knows 0/1: literal source text is
                 * glob-active, i.e. unquoted. Views are not NUL-terminated,
                 * so give it private NUL-terminated copies. */
                char* nonnull patbuf = xstrndup(f->s, f->len);
                unsigned char* nonnull qbuf = xmalloc(f->len + 1);
                memcpy(qbuf, f->q, f->len);
                qbuf[f->len] = 0;
                for (size_t i = 0; i < f->len; i++)
                        if (qbuf[i] == 2)
                                qbuf[i] = 0;
                strvec res;
                sv_init(&res);
                res.a = a;
                res.elems_in_arena = a != NULL;
                glob_walk(sh, a, patbuf, qbuf, "", &res, 0);
                free(patbuf);
                free(qbuf);
                if (res.len)
                        sh_qsort(res.v, res.len, sizeof(char*), str_ptr_cmp);
                globignore_filter(sh, a, &res, 0);
                if (res.len == 0) {
                        char* nonnull lit = field_literal(a, f);
                        glob_failed(sh, a, lit, f, out);
                        out_strfree(a, lit);
                } else {
                        for (size_t i = 0; i < res.len; i++)
                                sv_push_owned(out, res.v[i]);
                        res.len = 0; /* elements transferred to out */
                }
                sv_free(&res);
                return;
        }
        if (!has_glob_chars(f)) {
                sv_push_owned(out, field_literal(a, f));
                return;
        }
        char* nonnull pat = make_glob_pattern(a, f);
        glob_t g;
        memset(&g, 0, sizeof(g));
        int flags = 0;
#ifdef GLOB_PERIOD
        if (sh->shopts.dotglob || globignore_set(sh))
                flags |= GLOB_PERIOD;
#endif
        int r = glob(pat, flags, NULL, &g);
        strvec res;
        sv_init(&res);
        res.a = a;
        res.elems_in_arena = a != NULL;
        if (r == 0) {
                for (size_t i = 0; i < g.gl_pathc; i++) {
                        const char* nonnull p = g.gl_pathv[i];
                        size_t l = strlen(p);
                        if (sh->shopts.globskipdots) {
                                /* bash never matches . or .. then */
                                if (!strcmp(p, ".") || !strcmp(p, ".."))
                                        continue;
                                if (l >= 2 && !strcmp(p + l - 2, "/."))
                                        continue;
                                if (l >= 3 && !strcmp(p + l - 3, "/.."))
                                        continue;
                        }
                        sv_push_owned(&res, out_strdup(a, p));
                }
                globfree(&g);
        }
        globignore_filter(sh, a, &res, 0);
        if (r != 0 || res.len == 0) {
                if (r == 0 || r == GLOB_NOMATCH) {
                        glob_failed(sh, a, pat, f, out);
                } else {
                        sv_push_owned(out, field_literal(a, f));
                }
        } else {
                for (size_t i = 0; i < res.len; i++)
                        sv_push_owned(out, res.v[i]);
                res.len = 0; /* elements transferred to out */
        }
        sv_free(&res);
        out_strfree(a, pat);
}

/* ================= public API ================= */

static void finish_fields(shell* nonnull sh, xfields* nonnull xf, int flags, strvec* nonnull out)
{
        arena* nullable da = (out->elems_in_arena && out->a) ? out->a : NULL;
        int do_glob = (flags & XF_GLOB) != 0;
        if (flags & XF_SPLIT) {
                const char* nonnull ifs = shell_ifs(sh);
                unsigned char ifs_tbl[256];
                const unsigned char* nullable tbl = NULL;
                if (!(ifs[0] == ' ' && ifs[1] == '\t' && ifs[2] == '\n' && ifs[3] == '\0')) {
                        memset(ifs_tbl, 0, sizeof(ifs_tbl));
                        for (const char* nonnull p = ifs; *p; p++)
                                ifs_tbl[(unsigned char)*p] = 1;
                        tbl = ifs_tbl;
                }
                for (size_t i = 0; i < xf->len; i++)
                        split_one(sh, da, &xf->v[i], do_glob, ifs, tbl, out);
                return;
        }

        int any = 0;
        for (size_t i = 0; i < xf->len; i++) {
                xfield* nonnull f = &xf->v[i];
                if (f->len == 0 && !f->has_quoted)
                        continue;
                any = 1;
                if (do_glob && f->has_glob && !sh->opts.noglob)
                        glob_field(sh, da, f, out);
                else
                        sv_push(out, field_literal(da, f));
        }
        if (!any)
                sv_push(out, out_strdup(da, ""));
}

/* compile a runtime word into scratch: the word and its strings live only
 * for this expansion, so the command arena serves when one is active */
static arena* nullable rt_arena(shell* nonnull sh, arena* nonnull local)
{
        arena* nullable a = sh_scratch_arena(sh);
        if (a)
                return a;
        arena_init(local);
        return local;
}

/* ---- word IR walker ---- */

static void expand_tilde_part(expctx* nonnull e, const char* nonnull text)
{
        const char* nonnull end = text + strlen(text);
        const char* nonnull q = text + 1;
        while (q < end && *q != '/' && *q != ':')
                q++;
        char* nonnull user = xstrndup(text + 1, (size_t)(q - text - 1));
        const char* nullable home = NULL;
        if (!*user)
                home = var_get_str(e->sh->scope, "HOME");
        else if (!strcmp(user, "+"))
                home = var_get_str(e->sh->scope, "PWD");
        else if (!strcmp(user, "-"))
                home = var_get_str(e->sh->scope, "OLDPWD");
        else {
                struct passwd* nullable pw = getpwnam(user);
                if (pw)
                        home = pw->pw_dir;
        }
        free(user);
        if (home)
                emit_res(e, home, 1);
        else
                xf_puts(e->xf, text, 0);
}

/* $(<file): bash reads the file without running a subshell */
static int ast_is_input_redirect(command* nullable ast, word * nonnull * nonnull target)
{
        if (!ast || ast->type != CMD_SIMPLE)
                return 0;
        if (ast->u.simple.elems)
                return 0;
        redirect* nullable r = ast->redirs;
        if (!r || r->next || r->type != REDIR_IN)
                return 0;
        *target = r->target;
        return 1;
}

/* $(<file): bash reads the file without running a subshell (subst.c:
 * command_substitute); the file contents have trailing newlines stripped
 * like any command substitution.  STATUS is 0 on success, 1 if the file
 * cannot be opened. */
static char* nonnull read_file_strip_newlines(const char* nonnull path, int* nonnull status)
{
        int fd = open(path, O_RDONLY);
        if (fd < 0) {
                warnx_("%s: %s", path, strerror(errno));
                *status = 1;
                return xstrdup("");
        }
        char* nonnull r = read_fd_strip_newlines(fd, 1);
        close(fd);
        *status = 0;
        return r;
}

/* Execute one command-substitution AST and append its output.
 *
 * bash runs the body in a subshell, strips trailing newlines from the
 * output, and records the exit status as $? so later expansions on the
 * same command line see it (bash subst.c: command_substitute).  `$(...)'
 * and backticks share this tail once the two special routes (funsub
 * without fork, $(<file) direct read -- handled by the caller) are out of
 * the way; in double quotes the result is marked quoted so splitting and
 * globbing leave it intact.
 *
 * Resources: the hook returns a heap string (or NULL -> ""); freed here.
 * Output bytes are copied into e->xf, whose buffers live in the command's
 * scratch arena (or xf_arena for expand_to_string).  AST is borrowed from
 * the parsed word and outlives the call. */
static void expand_cmdsub_ast(expctx* nonnull e, command* nullable ast)
{
        char* nonnull res = e->sh->hooks.cmdsub_ast ? e->sh->hooks.cmdsub_ast(e->sh, ast)
                                                    : xstrdup("");
        /* later expansions on the same command line see the
         * command substitution's status as $? (bash) */
        if (e->sh->lc.subst >= 0)
                e->sh->lc.status = e->sh->lc.subst;
        emit_res(e, res, e->in_dq);
        if (e->in_dq)
                xf_mark_quoted(e->xf);
        free(res);
}

static void expand_parts(expctx* nonnull e, const word_part* nullable parts)
{
        for (; parts; parts = parts->next) {
                int save = e->in_dq;
                e->in_dq = (parts->quoted || e->force_dq) ? 1 : 0;
                switch (parts->type) {
                case WE_LITERAL: {
                        int qv = (parts->quoted || e->in_dq) ? 1 : (e->oparg ? 0 : 2);
                        xf_put_run(e->xf, parts->u.lit.text, parts->u.lit.len, qv);
                        break;
                }
                case WE_PARAM:
                        expand_param_part(e, parts);
                        break;
                case WE_ARITH:
                        expand_arith_part(e, parts);
                        break;
                case WE_CMDSUB: {
                        if (parts->nofork && e->sh->hooks.run_ast_capture) {
                                char* nullable res = NULL;
                                e->sh->hooks.run_ast_capture(e->sh, parts->u.cmdsub.ast,
                                                             parts->valsub, &res);
                                /* later expansions on the same command line see
                                 * the funsub's status as $? (bash) */
                                if (!parts->valsub && e->sh->lc.subst >= 0)
                                        e->sh->lc.status = e->sh->lc.subst;
                                emit_res(e, res ? res : "", e->in_dq);
                                if (e->in_dq)
                                        xf_mark_quoted(e->xf);
                                free(res);
                                break;
                        }
                        word* nullable ft = NULL;
                        if (ast_is_input_redirect(parts->u.cmdsub.ast, &ft)) {
                                strvec fv;
                                sv_init(&fv);
                                fv.a = sh_scratch_arena(e->sh);
                                expand_word_ir(e->sh, ft, XF_TILDE, &fv);
                                const char* nullable path = fv.len ? fv.v[0] : "";
                                int status = 1;
                                char* nonnull content = read_file_strip_newlines(path, &status);
                                e->sh->lc.subst = status;
                                e->sh->lc.status = status;
                                emit_res(e, content, e->in_dq);
                                if (e->in_dq)
                                        xf_mark_quoted(e->xf);
                                free(content);
                                sv_free(&fv);
                                break;
                        }
                        expand_cmdsub_ast(e, parts->u.cmdsub.ast);
                        break;
                }
                case WE_BACKTICK: {
                        /* `...` parses to the same AST shape as $(...); its
                         * backslash rules were already applied while
                         * compiling the word, so expansion matches */
                        expand_cmdsub_ast(e, parts->u.cmdsub.ast);
                        break;
                }
                case WE_PROCSUB: {
                        int fds[2] = {-1, -1};
                        if (pipe(fds) == 0) {
                                /* register before forking: the CLOEXEC flag must
                                 * be in the child's copy of the descriptor */
                                register_procsub_fd(e->sh, parts->u.procsub.direction ? fds[1] : fds[0]);
                                int child_in = parts->u.procsub.direction ? fds[0] : -1;
                                int child_out = parts->u.procsub.direction ? -1 : fds[1];
                                if (e->sh->hooks.spawn_ast) {
                                        pid_t cpid = e->sh->hooks.spawn_ast(e->sh, parts->u.procsub.ast,
                                                                            child_in, child_out);
                                        if (cpid > 0)
                                                e->sh->lc.bg_pid = cpid; /* $! */
                                }
                                if (parts->u.procsub.direction)
                                        close(fds[0]);
                                else
                                        close(fds[1]);
                        }
                        char buf[64];
                        snprintf(buf, sizeof(buf), "/dev/fd/%d",
                                 parts->u.procsub.direction ? fds[1] : fds[0]);
                        emit_res(e, buf, 1);
                        break;
                }
                case WE_ANSI_C:
                        emit_res(e, parts->u.ansi_c.text, 1);
                        break;
                case WE_TILDE:
                        expand_tilde_part(e, parts->u.tilde.text);
                        break;
                }
                e->in_dq = save;
        }
}

/* concatenated literals and plain scalar parameters that produce a single
 * literal field: build it once in the output arena, skipping xfields */
static int expand_simple_word_fast(shell* nonnull sh, const word* nonnull w, int flags, strvec* nonnull out)
{
        sw_piece pieces[SW_MAX_PARTS];
        size_t np = 0;
        size_t total = 0;
        const char* nullable ifs = NULL;
        int need_ifs = (flags & XF_SPLIT) != 0;
        int do_glob = (flags & XF_GLOB) && !sh->opts.noglob;

        for (const word_part* nullable p = w->parts; p; p = p->next) {
                const char* s;
                size_t n;
                if (p->type == WE_LITERAL) {
                        s = p->u.lit.text;
                        n = p->u.lit.len;
                        if (!p->quoted) {
                                if ((flags & XF_TILDE) && n > 0 && s[0] == '~')
                                        return 0;
                                if (do_glob && has_glob_candidate(s, n))
                                        return 0;
                        }
                } else if (p->type == WE_PARAM) {
                        const char* val = NULL;
                        if (!plain_scalar_lookup(sh, p, &val))
                                return 0;
                        s = val;
                        n = strlen(val);
                        if (!p->quoted) {
                                if (do_glob && has_glob_candidate(s, n))
                                        return 0;
                                if (need_ifs && n > 0) {
                                        if (!ifs)
                                                ifs = shell_ifs(sh);
                                        if (value_has_ifs(s, n, ifs))
                                                return 0;
                                }
                        }
                } else {
                        return 0;
                }
                if (n == 0)
                        continue;
                if (np == SW_MAX_PARTS)
                        return 0;
                pieces[np].p = s;
                pieces[np].n = n;
                np++;
                total += n;
        }
        if (np == 0)
                return 0;

        arena* nullable da = (out->elems_in_arena && out->a) ? out->a : NULL;
        char* nonnull res = da ? arena_alloc(da, total + 1) : xmalloc(total + 1);
        size_t k = 0;
        for (size_t i = 0; i < np; i++) {
                memcpy(res + k, pieces[i].p, pieces[i].n);
                k += pieces[i].n;
        }
        res[k] = '\0';
        sv_push(out, res);
        return 1;
}

static char* nonnull pattern_from_xfields(xfields* nonnull xf, unsigned char* nonnull* nonnull qmask)
{
        /* join all fields with space (there is normally one) */
        strbuf b;
        sb_init(&b);
        size_t total = 0;
        for (size_t i = 0; i < xf->len; i++)
                total += xf->v[i].len + (i ? 1 : 0);
        unsigned char* nonnull q = xmalloc(total + 1);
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
static word* nullable compile_runtime_word(shell* nonnull sh, arena* nonnull a, const char* nonnull text, int flags,
                                           int* nonnull ok)
{
        return parser_compile_string_word(a, text, strlen(text), sh->shopts.extglob,
                                          sh->opts.braceexpand, flags, ok);
}

char* nonnull sh_prompt_expand_ex(shell* nonnull sh, const char* nonnull s, int line_editing)
{
        strbuf b;
        sb_init(&b);
        int protect = sh->shopts.promptvars || sh->opts.posix;
        const char* nonnull p = s;
        while (*p) {
                char c = *p++;
                if (c == '!' && sh->opts.posix) {
                        if (*p == '!') {
                                sb_putc(&b, '!');
                                p++;
                        } else {
                                char num[32];
                                snprintf(num, sizeof(num), "%d", evil_readline_history_number());
                                prompt_put_value(sh, &b, num, protect);
                        }
                        continue;
                }
                if (c != '\\') {
                        sb_putc(&b, c);
                        continue;
                }
                if (!*p) {
                        sb_putc(&b, '\\');
                        break;
                }
                char e = *p++;
                switch (e) {
                case '0':
                case '1':
                case '2':
                case '3':
                case '4':
                case '5':
                case '6':
                case '7': {
                        unsigned int n = (unsigned int)(e - '0');
                        int cnt = 1;
                        while (cnt < 3 && *p >= '0' && *p <= '7') {
                                n = n * 8 + (unsigned int)(*p - '0');
                                p++;
                                cnt++;
                        }
                        if (n != 0)
                                sb_putc(&b, (int)(n & 0xff));
                        break;
                }
                case 'a':
                        sb_putc(&b, '\a');
                        break;
                case 'e':
                        sb_putc(&b, 27);
                        break;
                case 'r':
                        sb_putc(&b, '\r');
                        break;
                case '\\':
                        sb_putc(&b, '\\');
                        break;
                case 'n':
                        if (line_editing)
                                sb_putc(&b, '\r');
                        sb_putc(&b, '\n');
                        break;
                case 'u': {
                        const char* nullable u = NULL;
                        struct passwd* nullable pw = getpwuid(geteuid());
                        if (pw)
                                u = pw->pw_name;
                        if (!u)
                                u = var_get_str(sh->scope, "USER");
                        prompt_put_value(sh, &b, u ? u : "", protect);
                        break;
                }
                case 'h':
                case 'H': {
                        char h[256] = "";
                        gethostname(h, sizeof(h) - 1);
                        if (e == 'h') {
                                char* nullable dot = strchr(h, '.');
                                if (dot)
                                        *dot = '\0';
                        }
                        prompt_put_value(sh, &b, h, protect);
                        break;
                }
                case 'w':
                case 'W': {
                        char* nonnull dir = prompt_dir(sh, e == 'W');
                        prompt_put_value(sh, &b, dir, protect);
                        free(dir);
                        break;
                }
                case '$': {
                        char ch = geteuid() == 0 ? '#' : '$';
                        char tmp[2] = {ch, '\0'};
                        prompt_put_value(sh, &b, tmp, protect);
                        break;
                }
                case 's':
                        prompt_put_value(sh, &b, "evil", protect);
                        break;
                case 'v':
                case 'V':
                        prompt_version(sh, &b, e == 'V', protect);
                        break;
                case 'd':
                case 't':
                case 'T':
                case '@':
                case 'A': {
                        char buf[128];
                        time_t now = time(NULL);
                        struct tm* nullable tm = localtime(&now);
                        size_t n = 0;
                        if (!tm) {
                                memcpy(buf, "??", 3);
                                n = 2;
                        } else {
                                const char* nullable fmt = "%a %b %d";
                                if (e == 't')
                                        fmt = "%H:%M:%S";
                                else if (e == 'T')
                                        fmt = "%I:%M:%S";
                                else if (e == '@')
                                        fmt = "%I:%M %p";
                                else if (e == 'A')
                                        fmt = "%H:%M";
                                n = strftime(buf, sizeof(buf), fmt, tm);
                        }
                        buf[sizeof(buf) - 1] = '\0';
                        prompt_put_value(sh, &b, buf, protect);
                        (void)n;
                        break;
                }
                case 'D': {
                        if (*p != '{') {
                                sb_puts(&b, "\\D");
                                break;
                        }
                        p++;
                        const char* nonnull fstart = p;
                        while (*p && *p != '}')
                                p++;
                        size_t flen = (size_t)(p - fstart);
                        if (*p == '}')
                                p++;
                        char* nonnull fmt = xmalloc(flen + 1);
                        memcpy(fmt, fstart, flen);
                        fmt[flen] = '\0';
                        if (!*fmt) {
                                free(fmt);
                                fmt = xstrdup("%X");
                        }
                        char buf[256];
                        time_t now = time(NULL);
                        struct tm* nullable tm = localtime(&now);
                        if (!tm) {
                                memcpy(buf, "??", 3);
                        } else {
                                size_t n = strftime(buf, sizeof(buf), fmt, tm);
                                if (n == 0)
                                        buf[0] = '\0';
                        }
                        buf[sizeof(buf) - 1] = '\0';
                        prompt_put_value(sh, &b, buf, protect);
                        free(fmt);
                        break;
                }
                case 'j': {
                        int count = 0;
                        for (job* nullable j = sh->js.jobs; j; j = j->next)
                                if (!j->done)
                                        count++;
                        char num[32];
                        snprintf(num, sizeof(num), "%d", count);
                        sb_puts(&b, num);
                        break;
                }
                case '!': {
                        char num[32];
                        size_t n = (size_t)evil_readline_history_number();
                        if (!line_editing && n > 1)
                                n--;
                        snprintf(num, sizeof(num), "%zu", n);
                        sb_puts(&b, num);
                        break;
                }
                case '#': {
                        char num[32];
                        snprintf(num, sizeof(num), "%d", sh->sess.cmd_number);
                        sb_puts(&b, num);
                        break;
                }
                case 'l': {
                        const char* nullable tty = ttyname(fileno(stdin));
                        if (tty) {
                                const char* nullable slash = strrchr(tty, '/');
                                tty = slash ? slash + 1 : tty;
                        } else {
                                tty = "tty";
                        }
                        prompt_put_value(sh, &b, tty, protect);
                        break;
                }
                case '[':
                        if (line_editing)
                                sb_putc(&b, '\001');
                        break;
                case ']':
                        if (line_editing)
                                sb_putc(&b, '\002');
                        break;
                default:
                        sb_putc(&b, '\\');
                        sb_putc(&b, e);
                        break;
                }
        }
        char* nonnull decoded = sb_finish(&b);
        if (!protect)
                return decoded;
        char* nonnull expanded = prompt_expand_vars(sh, decoded);
        free(decoded);
        return expanded;
}

char* nonnull sh_prompt_expand(shell* nonnull sh, const char* nonnull s)
{
        return sh_prompt_expand_ex(sh, s, sh->sess.interactive);
}

void expand_word_ir(shell* nonnull sh, const word* nullable w, int flags, strvec* nonnull out)
{
        if (!w)
                return;
        if (!w->parts) {
                /* no IR: only an explicit empty word still yields a field */
                if (w->explicit_empty) {
                        arena_checkpoint cp = arena_save(&sh->ec.xf_arena);
                        xfields xf;
                        xfs_init(&xf, &sh->ec.xf_arena);
                        xf_new_field(&xf);
                        xf_mark_quoted(&xf);
                        finish_fields(sh, &xf, flags, out);
                        xf_free(&xf);
                        arena_restore(&sh->ec.xf_arena, cp);
                }
                return;
        }
        const word_part* nonnull fp = w->parts;
        if (!fp->next && fp->type == WE_LITERAL && fp->u.lit.len > 0) {
                int quoted = fp->quoted;
                int tilde = !quoted && (flags & XF_TILDE) && fp->u.lit.text[0] == '~';
                int maybe_glob = !quoted && (flags & XF_GLOB) &&
                                 has_glob_candidate(fp->u.lit.text, fp->u.lit.len);
                if (!tilde && !maybe_glob) {
                        arena* nullable da = (out->elems_in_arena && out->a) ? out->a : NULL;
                        sv_push(out, out_strndup(da, fp->u.lit.text, fp->u.lit.len));
                        return;
                }
        }
        if (expand_simple_word_fast(sh, w, flags, out))
                return;
        arena_checkpoint cp = arena_save(&sh->ec.xf_arena);
        xfields xf;
        xfs_init(&xf, &sh->ec.xf_arena);
        expctx e = {.sh = sh,
                    .xf = &xf,
                    .in_dq = 0,
                    .depth = 0,
                    .split = (flags & XF_SPLIT) != 0,
                    .case_word = (flags & XF_CASE) != 0};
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
        arena_restore(&sh->ec.xf_arena, cp);
}

static char* nonnull expand_word_to_string_ir_ex(shell* nonnull sh, const word* nullable w,
                                                 int arith_protect)
{
        if (!w)
                return xstrdup("");
        if (!w->parts)
                return xstrdup(w->explicit_empty ? "" : (w->text ? w->text : ""));
        if (!w->parts->next && w->parts->type == WE_LITERAL)
                return xstrndup(w->parts->u.lit.text, w->parts->u.lit.len);
        if (!w->parts->next && w->parts->type == WE_PARAM) {
                /* plain ${name}: skip the field machinery entirely */
                const word_part* nonnull p = w->parts;
                const param* nonnull pp = &p->u.param;
                const char* nonnull nm = pp->target;
                if (pp->op == POP_NONE && nm[0] && !pp->has_sub && !pp->length &&
                    !pp->indirect && strcmp(nm, "@") && strcmp(nm, "*")) {
                        int at, star;
                        pval v = get_named(sh, nm, NULL, 0, &at, &star);
                        expctx e = {.sh = sh};
                        check_nounset(&e, nm, pp->op, &v, at, star);
                        char* nonnull r;
                        if (v.n == 1 && !v.a) { /* own the string: hand it over */
                                r = v.v[0];
                                v.v[0] = NULL;
                        } else if (v.n == 0) {
                                r = xstrdup("");
                        } else {
                                r = join_vals(v.v, v.n, "");
                        }
                        pval_free(&v);
                        if (arith_protect) {
                                char* nonnull esc = q_arith_escape_dup(r);
                                free(r);
                                r = esc;
                        }
                        return r;
                }
        }
        arena_checkpoint cp = arena_save(&sh->ec.xf_arena);
        xfields xf;
        xfs_init(&xf, &sh->ec.xf_arena);
        expctx e = {.sh = sh, .xf = &xf, .in_dq = 0, .depth = 0, .arith_protect = arith_protect};
        expand_parts(&e, w->parts);
        char* nonnull r = join_vals_all(&xf);
        xf_free(&xf);
        arena_restore(&sh->ec.xf_arena, cp);
        return r;
}

char* nonnull expand_word_to_string_ir(shell* nonnull sh, const word* nullable w)
{
        return expand_word_to_string_ir_ex(sh, w, 0);
}

char* nonnull expand_pattern(shell* nonnull sh, const char* nonnull text, unsigned char* nonnull* nonnull qmask)
{
        arena local;
        int owned = sh_scratch_arena(sh) == NULL;
        arena* nullable a = rt_arena(sh, &local);
        int ok = 0;
        word* nullable w = compile_runtime_word(sh, a, text, 0, &ok);
        if (!ok) {
                if (owned)
                        arena_destroy(&local);
                sh_expand_error(sh, 1, "bad substitution: %s", text);
                return xstrdup("");
        }
        if (!w->parts) {
                /* nothing to expand (empty word): a literal pattern */
                const char* nonnull t = w->explicit_empty ? "" : (w->text ? w->text : "");
                size_t n = strlen(t);
                unsigned char* nonnull q = xmalloc(n + 1);
                memset(q, 1, n);
                q[n] = 0;
                char* nonnull r = xstrdup(t);
                if (owned)
                        arena_destroy(&local);
                *qmask = q;
                return r;
        }
        char* nonnull r = expand_pattern_word(sh, w, qmask);
        if (owned)
                arena_destroy(&local);
        return r;
}

char* nonnull expand_pattern_word(shell* nonnull sh, const word* nullable w, unsigned char* nonnull* nonnull qmask)
{
        if (!w || !w->parts)
                return expand_pattern(sh, w ? w->text : "", qmask);
        /* all-literal parts: the field would be their concatenation */
        size_t total = 0;
        int all_lit = 1;
        for (const word_part* nullable p = w->parts; p; p = p->next) {
                if (p->type != WE_LITERAL) {
                        all_lit = 0;
                        break;
                }
                total += p->u.lit.len;
        }
        if (all_lit) {
                char* nonnull r = xmalloc(total + 1);
                unsigned char* nonnull q = xmalloc(total + 1);
                size_t k = 0;
                for (const word_part* nullable p = w->parts; p; p = p->next) {
                        memcpy(r + k, p->u.lit.text, p->u.lit.len);
                        memset(q + k, p->quoted ? 1 : 0, p->u.lit.len);
                        k += p->u.lit.len;
                }
                r[total] = 0;
                q[total] = 0;
                *qmask = q;
                return r;
        }
        arena_checkpoint cp = arena_save(&sh->ec.xf_arena);
        xfields xf;
        xfs_init(&xf, &sh->ec.xf_arena);
        expctx e = {.sh = sh, .xf = &xf, .in_dq = 0, .depth = 0};
        expand_parts(&e, w->parts);
        char* nonnull r = pattern_from_xfields(&xf, qmask);
        xf_free(&xf);
        arena_restore(&sh->ec.xf_arena, cp);
        return r;
}

/* Compile runtime TEXT and expand it to one string.
 *
 * bash has no parse-time word tree for strings that only appear while
 * expanding: an assignment's right-hand side (the parser stops at the
 * unquoted `='), the operand words of ${x:-word} / ${x#pattern}, and
 * arithmetic bodies kept as raw text (see ast.h CMD_ARITH) are re-scanned
 * with the same quoting rules as ordinary words (bash word.c:
 * param_expand / expand_word_internal).  Malformed syntax in those strings
 * is therefore an expansion-time "bad substitution", not a parse error:
 * the parser never saw these bytes, and bash only reports them when the
 * command actually expands them.
 *
 * We reuse the parser's word compiler so quote handling cannot drift from
 * parse-time words, then run the normal expander on the resulting IR.
 * FLAGS are the context's WCF_* switches (parser.h): tilde and process
 * substitution are only legal where bash accepts them, and arithmetic text
 * compiles with WCF_ARITH so quotes stay literal inside $((...)).
 *
 * Resources: the word IR and every string it points to live in the scratch
 * arena of the command being expanded (sh_scratch_arena) so they die with
 * that command; if no command arena is active, LOCAL is created and
 * destroyed before returning (owned).  The returned string is a separate
 * heap copy owned by the caller.
 */
static char* nonnull expand_runtime_word(shell* nonnull sh, const char* nonnull text, int flags)
{
        arena local;
        int owned = sh_scratch_arena(sh) == NULL;
        arena* nullable a = rt_arena(sh, &local);
        int ok = 0;
        word* nullable w = compile_runtime_word(sh, a, text, flags, &ok);
        if (!ok) {
                if (owned)
                        arena_destroy(&local);
                sh_expand_error(sh, 1, "bad substitution: %s", text);
                return xstrdup("");
        }
        char* nonnull r = expand_word_to_string_ir_ex(sh, w, (flags & WCF_ARITH) != 0);
        if (owned)
                arena_destroy(&local);
        return r;
}

/* RHS of a scalar/array assignment.  bash expands `~' after `=' and every
 * unquoted `:' (PATH-style lists), and allows process substitution on the
 * RHS, hence WCF_TILDE | WCF_ASSIGN | WCF_PROCSUB. */
char* nonnull expand_assignment_value(shell* nonnull sh, const char* nonnull rhs)
{
        return expand_runtime_word(sh, rhs, WCF_TILDE | WCF_ASSIGN | WCF_PROCSUB);
}

/* Ordinary word-level expansion of TEXT (no tilde or process substitution
 * in arithmetic/name contexts). */
char* nonnull expand_to_string(shell* nonnull sh, const char* nonnull text)
{
        return expand_runtime_word(sh, text, 0);
}

/* Arithmetic text: bash expands `$((...))' / subscripts with Q_ARITH, where
 * double-quote escapes are honored but single quotes stay literal and are
 * left for the arithmetic parser to reject as an operand error. */
char* nonnull expand_arith_string(shell* nonnull sh, const char* nonnull text)
{
        return expand_runtime_word(sh, text, WCF_ARITH);
}

char* nonnull expand_arith_word(shell* nonnull sh, const struct word* nullable w)
{
        return expand_word_to_string_ir_ex(sh, w, 1);
}

int expand_text_needs_pass(const char* nonnull text)
{
        for (; *text; text++)
                if (*text == '$' || *text == '`' || *text == '\\' || *text == '\'' ||
                    *text == '"' || *text == '#')
                        return 1;
        return 0;
}

/* Bash name grammar: `name ::= [_A-Za-z][_A-Za-z0-9]*' (POSIX.1 3.231,
 * bash general.c: legal_identifier).  Unlike some other shells, `:' is not
 * allowed and a digit may not start a name.  Single implementation for
 * assignment/subscript validation, `declare'/`local'/nameref targets, and
 * the `for name' variable check (they used to be three static copies). */
int sh_is_valid_name(const char* nullable s)
{
        if (!s || !(*s == '_' || isalpha((unsigned char)*s)))
                return 0;
        for (s++; *s; s++)
                if (!(*s == '_' || isalnum((unsigned char)*s)))
                        return 0;
        return 1;
}

int sh_eval_subscript(shell* nonnull sh, const char* nullable sub, intmax_t* nonnull out)
{
        if (!sub || !*sub)
                return 2;
        /* Arithmetic expansion keeps literal quotes: single quotes and
         * backslashes stay in the expression and cause operand-expected errors,
         * while double quotes are stripped (bash's Q_ARITH|Q_DOUBLE_QUOTES). */
        char* nonnull se = expand_arith_string(sh, sub);
        if (!*se) {
                /* `a[$unset]' expands to an empty arithmetic expression = 0;
                 * only a literal empty subscript `a[]' is rejected above */
                free(se);
                *out = 0;
                return 0;
        }
        int err = 0;
        intmax_t idx = arith_eval(sh, se, &err);
        free(se);
        if (err)
                return 1;
        *out = idx;
        return 0;
}

int assign_name_value(shell* nonnull sh, const char* nonnull nref, const char* nonnull value)
{
        char* nonnull name = xstrdup(nref);
        char* nullable sub = NULL;
        char* nullable br = strchr(name, '[');
        if (br) {
                char* nullable rb = strrchr(br, ']');
                if (!rb || rb[1]) {
                        warnx_("`%s': not a valid identifier", nref);
                        free(name);
                        return 1;
                }
                *rb = 0;
                sub = br + 1;
                *br = 0;
        }
        if (!sh_is_valid_name(name)) {
                warnx_("`%s': not a valid identifier", nref);
                free(name);
                return 1;
        }
        if (sh_var_noassign(sh, name)) {
                free(name);
                return 1;
        }
        char* nullable rsub = NULL;
        char* nullable final_name = NULL;
        int ref_conflict = 0;
        int circular = 0;
        var* nullable v = var_resolve_ex(sh->scope, name, sub, &rsub, &final_name,
                                         &ref_conflict, &circular);
        if (circular) {
                warnx_("warning: %s: circular name reference", name);
                free(final_name);
                free(rsub);
                free(name);
                return 1;
        }
        if (!v && ref_conflict) {
                warnx_("`%s': not a valid identifier", nref);
                free(final_name);
                free(rsub);
                free(name);
                return 1;
        }
        const char* nullable eff = rsub ? rsub : sub;
        const char* nullable target = final_name ? final_name : name;
        if (sh_var_noassign(sh, target)) {
                free(final_name);
                free(rsub);
                free(name);
                return 1;
        }
        if (!v) {
                /* unresolved nameref or a fresh variable */
                v = var_resolve(sh->scope, target, eff, NULL, NULL);
                if (!v)
                        v = var_set(sh->scope, target);
        }
        if (v->attrs & V_READONLY) {
                warnx_("%s: readonly variable", v->name);
                free(final_name);
                free(rsub);
                free(name);
                return 1;
        }
        int append = 0;
        char* nonnull val = sh_convert_value(sh, v, value, &append);
        int ret = sh_store_assignment(sh, v, eff, nref, append, val);
        free(val);
        free(final_name);
        free(rsub);
        free(name);
        return ret;
}
