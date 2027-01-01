// vim: set sw=8 ts=8 et:
/* brace expansion, ported from legacy sh-dev brace11.
 *
 * - output is a segment list: pieces point into the input (zero copy);
 *   only generated sequence text is allocated in the arena
 * - the scanner is a direct translation of bash 5.3 brace_gobbler
 * - the arena is supplied by the caller (parser-owned)
 *
 * evil adapter: pieces are flattened into one arena string per candidate
 * because the current word AST stores contiguous text.
 */

#include "brace.h"

/* ------------------------------------------------------------------ 字符 */

static inline bool brace_blank(int c)
{
        return c == ' ' || c == '\t' || c == '\n';
}

static inline bool is_digit(int c)
{
        return c >= '0' && c <= '9';
}

/* unsigned decimal -> buf (returns length).
 * Two digits per division: one wide divide per two output digits. */
static inline size_t utoa(unsigned long long v, char* nonnull buf)
{
        char tmp[24];
        size_t n = 0;
        while (v >= 100) {
                unsigned d = (unsigned)(v % 100);
                v /= 100;
                tmp[n++] = (char)('0' + (int)(d % 10));
                tmp[n++] = (char)('0' + (int)(d / 10));
        }
        if (v >= 10) {
                tmp[n++] = (char)('0' + (int)(v % 10));
                tmp[n++] = (char)('0' + (int)(v / 10));
        } else {
                tmp[n++] = (char)('0' + (int)v);
        }
        for (size_t i = 0; i < n; i++)
                buf[i] = tmp[n - 1 - i];
        return n;
}

static inline int adv_utf8(const char* nonnull s, size_t n, size_t i)
{
        if (i >= n)
                return (int)i;
        unsigned char c = (unsigned char)s[i];
        int w = 1;
        if (c >= 0xF0)
                w = 4;
        else if (c >= 0xE0)
                w = 3;
        else if (c >= 0xC0)
                w = 2;
        for (int k = 1; k < w && i + (size_t)k < n; k++)
                if (((unsigned char)s[i + k] & 0xC0) != 0x80)
                        return (int)(i + 1);
        return (int)((size_t)i + (size_t)w <= n ? i + (size_t)w : i + 1);
}

/* ------------------------------------------------------------ gobbler 状态 */

static void gob_init(GOB_T* nonnull g, const BRACE_CTX_T* nonnull ctx,
                     const char* nonnull s, size_t n, size_t at)
{
        g->s = s;
        g->n = n;
        g->i = at;
        g->level = 0;
        g->commas = 0;
        g->quoted = 0;
        g->pass_next = 0;
        g->btype = BT_NONE;
        g->opaque_depth = 0;
        g->ctx = ctx;
        g->base = (size_t)(s - ctx->root);
}

static inline void gob_adv(GOB_T* nonnull g)
{
        g->i = (size_t)adv_utf8(g->s, g->n, g->i);
}

/* Jump over a parser-protected span if one starts at the current byte. */
static int gob_try_skip_span(GOB_T* nonnull g)
{
        const BRACE_CTX_T* nullable c = g->ctx;
        if (!c || !c->spans || c->nspans == 0)
                return 0;
        size_t pos = g->base + g->i;
        size_t lo = 0, hi = c->nspans;
        while (lo < hi) {
                size_t mid = lo + (hi - lo) / 2;
                if (c->spans[mid].start < pos)
                        lo = mid + 1;
                else
                        hi = mid;
        }
        if (lo < c->nspans && c->spans[lo].start == pos && c->spans[lo].end > pos) {
                size_t end = c->spans[lo].end;
                if (end <= g->base + g->n && end > g->base) {
                        g->i = end - g->base;
                        return 1;
                }
        }
        return 0;
}

/* Backslash escape shared by the brace gobbler and the nested group skipper.
 *
 * bash's braces.c treats a backslash as escaping the next character except
 * inside single quotes (brace_gobbler: `quoted' state); this sets pass_next
 * so the next iteration skips that byte.  Returns 1 if the current byte was
 * the backslash and was consumed.
 *
 * Resources: mutates G's cursor/pass_next only; no allocation. */
static int gob_backslash(GOB_T* nonnull g, char c)
{
        if (c == '\\' && (g->quoted == 0 || g->quoted == '"' || g->quoted == '`')) {
                g->pass_next = 1;
                gob_adv(g);
                return 1;
        }
        return 0;
}

/* skip a whole `$( … )` / `<( … )` / `>( … )`, quotes and nesting included */
static void gob_skip_paren_group(GOB_T* nonnull g)
{
        gob_adv(g); /* $ < > */
        gob_adv(g); /* (     */
        int depth = 1;
        int saved_quoted = g->quoted;
        g->quoted = 0;
        while (g->i < g->n && depth > 0) {
                char c = g->s[g->i];
                if (g->pass_next) {
                        g->pass_next = 0;
                        gob_adv(g);
                        continue;
                }
                if (gob_backslash(g, c))
                        continue;
                if (g->quoted) {
                        if (c == (char)g->quoted)
                                g->quoted = 0;
                        gob_adv(g);
                        continue;
                }
                if (c == '"' || c == '\'' || c == '`') {
                        g->quoted = (int)(unsigned char)c;
                        gob_adv(g);
                        continue;
                }
                if (c == '(') {
                        depth++;
                        gob_adv(g);
                        continue;
                }
                if (c == ')') {
                        depth--;
                        gob_adv(g);
                        continue;
                }
                gob_adv(g);
        }
        g->quoted = saved_quoted;
}

/* direct translation of bash brace_gobbler (braces.c:638-805).
 * satisfy is '{' or '}'; typep receives btype.
 * Returns the char that ended the loop (0 = end of text). */
static int gobbler(GOB_T* nonnull g, int satisfy, int* nullable typep)
{
        g->commas = (satisfy == '}') ? 0 : 1; /* braces.c:648 */
        g->btype = BT_NONE;
        int c = 0;

        while (g->i < g->n && (c = (unsigned char)g->s[g->i]) != 0) {
                if (g->pass_next) {
                        g->pass_next = 0;
                        gob_adv(g);
                        continue;
                }
                if (gob_try_skip_span(g))
                        continue;

                /* backslash escapes next char except in single quotes */
                if (gob_backslash(g, c))
                        continue;

                /* treat ${ like \{ ; raise level when unquoted (braces.c:679) */
                if (c == '$' && g->i + 1 < g->n && g->s[g->i + 1] == '{' && g->quoted != '\'') {
                        g->pass_next = 1;
                        gob_adv(g);
                        if (g->quoted == 0)
                                g->level++;
                        continue;
                }

                if (g->quoted) {
                        if (c == g->quoted) {
                                g->quoted = 0;
                                gob_adv(g);
                                continue;
                        }
                        /* inside double quotes, $(...) / `...` have their own quoting */
                        if (g->quoted == '"' &&
                            (c == '$' || c == '<' || c == '>') && g->i + 1 < g->n && g->s[g->i + 1] == '(') {
                                gob_skip_paren_group(g);
                                continue;
                        }
                        if (g->quoted == '"' && c == '`') {
                                gob_adv(g); /* opening ` */
                                while (g->i < g->n && g->s[g->i] != '`') {
                                        if (g->s[g->i] == '\\' && g->i + 1 < g->n) {
                                                gob_adv(g);
                                                gob_adv(g);
                                                continue;
                                        }
                                        gob_adv(g);
                                }
                                if (g->i < g->n)
                                        gob_adv(g); /* closing ` */
                                continue;
                        }
                        gob_adv(g);
                        continue;
                }

                if (c == '"' || c == '\'' || c == '`') {
                        g->quoted = (int)(unsigned char)c;
                        gob_adv(g);
                        continue;
                }

                /* $( <( >( are atomic (braces.c:746) */
                if ((c == '$' || c == '<' || c == '>') && g->i + 1 < g->n && g->s[g->i + 1] == '(') {
                        gob_skip_paren_group(g);
                        continue;
                }

                if (c == satisfy && g->level == 0 && g->quoted == 0 && g->commas > 0) {
                        /* ignore an open brace surrounded by whitespace */
                        if (c == '{' &&
                            ((g->i == 0 || brace_blank((unsigned char)g->s[g->i - 1])) &&
                             (g->i + 1 < g->n && (brace_blank((unsigned char)g->s[g->i + 1]) ||
                                                  g->s[g->i + 1] == '}')))) {
                                gob_adv(g);
                                continue;
                        }
                        break;
                }

                if (c == '{') {
                        g->level++;
                } else if (c == '}' && g->level > 0) {
                        g->level--;
                } else if (satisfy == '}' && c == ',' && g->level == 0) {
                        g->btype = BT_COMMA;
                        g->commas++;
                } else if (satisfy == '}' && g->i + 1 < g->n && c == '.' && g->s[g->i + 1] == '.' &&
                           g->i + 2 < g->n && (unsigned char)g->s[g->i + 2] != (unsigned char)satisfy &&
                           g->level == 0 && g->btype == BT_NONE) {
                        /* `..` only counts before any comma -> comma wins */
                        g->btype = BT_SEQ;
                        g->commas++;
                }
                gob_adv(g);
        }
        if (g->i >= g->n)
                c = 0; /* end of text == no satisfy found */
        if (typep != NULL)
                *typep = g->btype;
        return c;
}

/* any top-level blank inside the amble invalidates the whole group */
static bool amble_is_clean(const BRACE_CTX_T* nonnull ctx, const char* nonnull s, size_t n)
{
        GOB_T g;
        gob_init(&g, ctx, s, n, 0);
        while (g.i < g.n) {
                if (gob_try_skip_span(&g))
                        continue;
                char c = g.s[g.i];

                if (c == '\\') {
                        g.i += 2; /* \x atomic */
                        continue;
                }
                if (c == '$' && g.i + 1 < g.n && g.s[g.i + 1] == '{') {
                        g.i += 2; /* ${ atomic */
                        g.level++;
                        continue;
                }
                if ((c == '$' || c == '<' || c == '>') && g.i + 1 < g.n && g.s[g.i + 1] == '(') {
                        gob_skip_paren_group(&g);
                        continue;
                }
                if (c == '"' || c == '\'' || c == '`') {
                        char close = c; /* no backslash escapes inside single quotes */
                        g.i++;
                        while (g.i < g.n) {
                                if (close != '\'' && g.s[g.i] == '\\' && g.i + 1 < g.n) {
                                        g.i += 2;
                                        continue;
                                }
                                if (g.s[g.i] == close) {
                                        g.i++;
                                        break;
                                }
                                g.i++;
                        }
                        continue;
                }
                if (brace_blank((unsigned char)c))
                        return false;
                gob_adv(&g);
        }
        return true;
}

/* ------------------------------------------------------------------ 分配 */

static void* nonnull br_alloc(BRACE_CTX_T* nonnull a, size_t size)
{
        return stalignalloc(a->ast, size, BR_ALIGN);
}

/* header + piece vector in one arena block: one allocation, one locality */
static BRACE_RES_T* nonnull br_res_new(BRACE_CTX_T* nonnull a, size_t npieces)
{
        size_t n = npieces ? npieces : 1;
        BRACE_RES_T* nonnull r = br_alloc(a, sizeof(BRACE_RES_T) + n * sizeof(BRACE_PIECE_T));
        r->n = npieces;
        r->v = (BRACE_PIECE_T*)(void*)(r + 1);
        return r;
}

/* Chunked text sink: generated strings are carved out of large arena
 * chunks instead of one tiny allocation each. */

static char* nonnull br_sink_take(BRACE_CTX_T* nonnull a, BR_SINK_T* nonnull k, size_t n)
{
        if (n > k->left) {
                size_t chunk = BR_TEXT_CHUNK;
                if (n > chunk)
                        chunk = n;
                else if (k->cur == NULL && n <= 4096)
                        chunk = n; /* small one-shot: avoid 64KB arena waste */
                k->cur = br_alloc(a, chunk);
                k->left = chunk;
        }
        char* nonnull r = k->cur;
        k->cur += n;
        k->left -= n;
        return r;
}

/* does the piece contain regions the brace scan treats as atomic? */
static inline bool has_atomic(const char* nonnull p, size_t n)
{
        for (size_t i = 0; i < n; i++) {
                char c = p[i];
                if (c == '"' || c == '\'' || c == '`' || c == '$' || c == '<' || c == '>')
                        return true;
        }
        return false;
}

static BRACE_RES_T* nonnull br_res_text(BRACE_CTX_T* nonnull a, const char* nonnull p, size_t len)
{
        BRACE_RES_T* nonnull r = br_res_new(a, 1);
        r->v[0].p = p;
        r->v[0].len = len;
        r->v[0].has_nested = has_atomic(p, len);
        r->v[0].nul = 0;
        return r;
}

/* empty result == exactly one zero-length literal piece */
static inline bool br_res_is_empty(const BRACE_RES_T* nonnull r)
{
        return r->n == 1 && r->v[0].has_nested == 0 && r->v[0].len == 0;
}

/* ------------------------------------------------------------------ 序列 */

/* a numeric sequence term: optional sign followed by digits */
static bool term_is_numeric(const char* nonnull s, size_t n)
{
        size_t i = 0;
        if (i < n && (s[i] == '-' || s[i] == '+'))
                i++;
        if (i >= n)
                return false;
        for (; i < n; i++)
                if (!is_digit((unsigned char)s[i]))
                        return false;
        return true;
}

/* parsed `a..b[..step]` body, ready to materialize */

/* parse the amble of a sequence group. false = not a sequence. */
static bool seq_parse(BRACE_CTX_T* nonnull a, const char* nonnull s, size_t n,
                      SEQSPEC_T* nonnull sp)
{
        size_t dpos[2];
        int nd = 0;
        for (size_t i = 0; i + 1 < n && nd < 2; i++) {
                if (s[i] == '\\')
                        i++;
                else if (s[i] == '.' && s[i + 1] == '.') {
                        dpos[nd++] = i;
                        i++;
                }
        }
        if (nd == 0)
                return false;

        const char* nonnull f = s;
        size_t flen = dpos[0];
        const char* nonnull t = s + dpos[0] + 2;
        size_t tlen = n - (dpos[0] + 2);
        const char* nullable st = NULL;
        size_t slen = 0;
        if (nd == 2) {
                st = s + dpos[1] + 2;
                slen = n - (dpos[1] + 2);
                tlen = dpos[1] - (dpos[0] + 2);
        }

        if (flen == 0 || tlen == 0)
                return false;

        bool numeric = term_is_numeric(f, flen);
        if (numeric) {
                if (!term_is_numeric(t, tlen))
                        return false;
        } else {
                /* char sequence: single alphabetic chars, not numeric endpoints */
                if (term_is_numeric(t, tlen) || flen != 1 || tlen != 1 ||
                    !isalpha((unsigned char)*f) || !isalpha((unsigned char)*t))
                        return false;
        }

        long long step = 1;
        if (nd == 2) {
                char buf[32];
                if (slen == 0 || slen >= sizeof(buf))
                        return false;
                memcpy(buf, st, slen);
                buf[slen] = '\0';
                char* nullable step_end = NULL;
                errno = 0;
                step = strtoll(buf, &step_end, 10);
                if (errno || !step_end || *step_end != '\0')
                        return false; /* trailing garbage: not a sequence */
                if (step == 0)
                        step = 1;
        }

        size_t width = 0;
        if (numeric) {
                size_t fs = (*f == '-' || *f == '+') ? 1 : 0;
                size_t ts = (*t == '-' || *t == '+') ? 1 : 0;
                int fz = flen > fs + 1 && f[fs] == '0';
                int tz = tlen > ts + 1 && t[ts] == '0';
                if (fz || tz)
                        width = flen > tlen ? flen : tlen;
        }

        long long from, to;
        char abuf[32], bbuf[32];
        if (numeric) {
                if (flen >= sizeof(abuf) || tlen >= sizeof(bbuf))
                        return false;
                memcpy(abuf, f, flen);
                abuf[flen] = '\0';
                memcpy(bbuf, t, tlen);
                bbuf[tlen] = '\0';
                errno = 0;
                from = strtoll(abuf, NULL, 10);
                to = strtoll(bbuf, NULL, 10);
                if (errno)
                        return false; /* overflow: bash leaves it literal */
        } else {
                from = (long long)(unsigned char)*f;
                to = (long long)(unsigned char)*t;
        }
        /* direction comes from from/to; magnitude from |step| */
        /* magnitude of step without overflowing on LLONG_MIN */
        unsigned long long umag = step < 0 ? (unsigned long long)(-(step + 1)) + 1
                                           : (unsigned long long)step;
        if (umag == 0)
                return false;
        int up = to >= from;
        unsigned long long diff = up ? (unsigned long long)to - (unsigned long long)from
                                     : (unsigned long long)from - (unsigned long long)to;
        unsigned long long ucnt = diff / umag + 1;
        if (ucnt > (unsigned long long)LLONG_MAX)
                return false;
        if ((size_t)ucnt > SIZE_MAX / sizeof(BRACE_RES_T)) {
                a->overflow = 1;
                return false;
        }
        sp->numeric = numeric;
        sp->from = from;
        sp->delta = up ? umag : (0 - umag);
        sp->ucnt = ucnt;
        sp->width = width;
        return true;
}

/* one term value -> NUL-terminated text in buf; returns length */
static inline size_t seq_format(const SEQSPEC_T* nonnull sp, long long v, char* nonnull buf,
                                size_t cap)
{
        if (!sp->numeric) {
                /* generated chars can be syntax-significant when the parser
                 * re-compiles the alternative text: {a..A} walks over both
                 * the backtick (kept literal via an escape) and the lone
                 * backslash (bash quote-removes it to an empty field) */
                if (v == '`') {
                        buf[0] = '\\';
                        buf[1] = '`';
                        buf[2] = '\0';
                        return 2;
                }
                if (v == '\\') {
                        buf[0] = '\'';
                        buf[1] = '\'';
                        buf[2] = '\0';
                        return 2;
                }
                buf[0] = (char)v;
                buf[1] = '\0';
                return 1;
        }
        char digits[24];
        unsigned long long mag = v < 0 ? (unsigned long long)(-(v + 1)) + 1 : (unsigned long long)v;
        size_t dl = utoa(mag, digits);
        size_t sign = v < 0 ? 1 : 0;
        size_t need = dl + sign;
        size_t tl = need < sp->width ? sp->width : need;
        if (tl + 1 > cap)
                tl = cap - 1; /* callers guarantee room; keep the write bounded */
        size_t pos = 0;
        if (sign)
                buf[pos++] = '-';
        while (pos < tl - dl)
                buf[pos++] = '0';
        memcpy(buf + pos, digits, dl);
        pos += dl;
        buf[pos] = '\0';
        return pos;
}

/* `{a..z..step}`. NULL = invalid sequence (treated literally upstream). */
static BRACE_LIST_T* nullable expand_seqterm(BRACE_CTX_T* nonnull a, const char* nonnull s, size_t n)
{
        SEQSPEC_T sp;
        if (!seq_parse(a, s, n, &sp))
                return NULL;

        BRACE_LIST_T* nonnull out = br_alloc(a, sizeof(BRACE_LIST_T));
        out->v = br_alloc(a, (size_t)sp.ucnt * sizeof(BRACE_RES_T));
        out->n = (size_t)sp.ucnt;
        /* piece vector in one block; generated text from a chunked sink */
        BRACE_PIECE_T* nonnull pieces = br_alloc(a, (size_t)sp.ucnt * sizeof(BRACE_PIECE_T));
        BR_SINK_T sink = {.cur = NULL, .left = 0};
        /* walk the values incrementally: from + k*step can overflow even
         * when every value itself is in range */
        long long v = sp.from;
        for (size_t k = 0; k < out->n; k++) {
                char tmp[64];
                size_t len = seq_format(&sp, v, tmp, sizeof(tmp));
                /* generated text lives in the arena, not in the input */
                char* nonnull d = br_sink_take(a, &sink, len + 1);
                memcpy(d, tmp, len + 1);
                BRACE_RES_T* nonnull r = &out->v[k];
                BRACE_PIECE_T* nonnull pc = &pieces[k];
                r->v = pc;
                r->n = 1;
                pc->p = d;
                pc->len = len;
                pc->has_nested = 0;
                pc->nul = 1;
                if (k + 1 < out->n)
                        v = (long long)((unsigned long long)v + sp.delta);
        }
        return out;
}

/* pure sequence at top level: fill the final string array directly, no
 * res/piece intermediate. NULL when the body is not a sequence. */
static char* nonnull* nullable seq_direct(BRACE_CTX_T* nonnull a, const char* nonnull s, size_t n,
                                          size_t* nonnull n_out)
{
        SEQSPEC_T sp;
        if (!seq_parse(a, s, n, &sp))
                return NULL;
        size_t count = (size_t)sp.ucnt;
        char* nonnull* nonnull out = br_alloc(a, count * sizeof(char*));
        BR_SINK_T sink = {.cur = NULL, .left = 0};
        long long v = sp.from;
        for (size_t k = 0; k < count; k++) {
                char tmp[64];
                size_t len = seq_format(&sp, v, tmp, sizeof(tmp));
                char* nonnull d = br_sink_take(a, &sink, len + 1);
                memcpy(d, tmp, len + 1);
                out[k] = d;
                if (k + 1 < count)
                        v = (long long)((unsigned long long)v + sp.delta);
        }
        *n_out = count;
        return out;
}

/* ------------------------------------------------------- amble / 列表拼接 */

static BRACE_LIST_T* nullable br_expand(BRACE_CTX_T* nonnull a, const char* nonnull s, size_t n, int top);

/* Cartesian concatenation of XS x YS into DST (already sized by caller).
 * Piece storage for all products is one arena block; an empty side is the
 * identity, matching bash array_concat. */
static void br_concat_lists(BRACE_CTX_T* nonnull a, BRACE_RES_T* nonnull dst,
                            const BRACE_LIST_T* nonnull xs, const BRACE_LIST_T* nonnull ys)
{
        size_t npieces = 0;
        for (size_t i = 0; i < xs->n; i++) {
                const BRACE_RES_T* nonnull x = &xs->v[i];
                int xe = br_res_is_empty(x);
                for (size_t j = 0; j < ys->n; j++) {
                        const BRACE_RES_T* nonnull y = &ys->v[j];
                        if (!xe && !br_res_is_empty(y))
                                npieces += x->n + y->n;
                }
        }
        BRACE_PIECE_T* nullable block = npieces
                                            ? br_alloc(a, npieces * sizeof(BRACE_PIECE_T))
                                            : NULL;
        size_t k = 0;
        for (size_t i = 0; i < xs->n; i++) {
                const BRACE_RES_T* nonnull x = &xs->v[i];
                int xe = br_res_is_empty(x);
                for (size_t j = 0; j < ys->n; j++) {
                        const BRACE_RES_T* nonnull y = &ys->v[j];
                        if (xe) {
                                dst[k++] = *y;
                                continue;
                        }
                        if (br_res_is_empty(y)) {
                                dst[k++] = *x;
                                continue;
                        }
                        BRACE_RES_T* nonnull r = &dst[k++];
                        r->n = x->n + y->n;
                        r->v = block;
                        block += r->n;
                        memcpy(r->v, x->v, x->n * sizeof(BRACE_PIECE_T));
                        memcpy(r->v + x->n, y->v, y->n * sizeof(BRACE_PIECE_T));
                }
        }
}

/* split amble on commas, recursively expand each part */
static BRACE_LIST_T* nullable expand_amble(BRACE_CTX_T* nonnull a, const char* nonnull s, size_t n)
{
        GOB_T g;
        gob_init(&g, a, s, n, 0);

        BRACE_LIST_T* nonnull out = br_alloc(a, sizeof(BRACE_LIST_T));
        size_t cap = 8;
        out->v = br_alloc(a, cap * sizeof(BRACE_RES_T));
        out->n = 0;

        size_t start = 0;
        int c = 1;
        while (c) {
                c = gobbler(&g, ',', NULL);
                size_t e = g.i;
                if (e > n)
                        e = n;
                BRACE_LIST_T* nullable part = br_expand(a, s + start, e - start, 0);
                if (part == NULL)
                        return NULL;
                for (size_t i = 0; i < part->n; i++) {
                        if (out->n >= cap) {
                                cap *= 2;
                                BRACE_RES_T* nonnull nv = br_alloc(a, cap * sizeof(BRACE_RES_T));
                                memcpy(nv, out->v, out->n * sizeof(BRACE_RES_T));
                                out->v = nv;
                        }
                        out->v[out->n++] = part->v[i];
                }
                if (g.i >= n)
                        break;
                g.i++; /* skip separator */
                start = g.i;
        }
        return out;
}

/* drop candidates whose text is empty (bash word layer behavior) */
static void drop_empty_results(BRACE_CTX_T* nonnull a, BRACE_LIST_T* nonnull l)
{
        (void)a;
        size_t w = 0;
        for (size_t i = 0; i < l->n; i++) {
                size_t len = 0;
                for (size_t k = 0; k < l->v[i].n; k++)
                        len += l->v[i].v[k].len;
                if (len == 0)
                        continue;
                l->v[w++] = l->v[i];
        }
        l->n = w;
}

static BRACE_LIST_T* nullable br_expand_impl(BRACE_CTX_T* nonnull a, const char* nonnull s, size_t n, int top);

static BRACE_LIST_T* nullable br_expand(BRACE_CTX_T* nonnull a, const char* nonnull s, size_t n, int top)
{
        if (a->depth >= 512) {
                a->overflow = 1;
                return NULL;
        }
        a->depth++;
        BRACE_LIST_T* nullable r = br_expand_impl(a, s, n, top);
        a->depth--;
        return r;
}

static BRACE_LIST_T* nullable br_expand_impl(BRACE_CTX_T* nonnull a, const char* nonnull s, size_t n, int top)
{
        GOB_T g;
        gob_init(&g, a, s, n, 0);

        /* find preamble: try `{` until a valid group is confirmed */
        size_t pre_end = 0;
        int c = 0;
        size_t amble_end = 0;
        int amble_bt = BT_NONE;
        BRACE_LIST_T* nullable seq_mid = NULL; /* validated above, reused below */
        for (;;) {
                c = gobbler(&g, '{', NULL);
                if (g.i >= n)
                        break;
                if (c != '{') {
                        g.i = 0;
                        pre_end = 0;
                        break;
                }
                size_t j = g.i + 1;
                GOB_T g2;
                gob_init(&g2, a, s, n, j);
                int bt = 0;
                int c2 = gobbler(&g2, '}', &bt);
                if (c2 != '}') {
                        /* no matching } : this { is literal */
                        g.i++;
                        continue;
                }
                if (bt == BT_SEQ) {
                        /* invalid sequence: keep looking after this brace */
                        BRACE_LIST_T* nullable m = expand_seqterm(a, s + g.i + 1, g2.i - (g.i + 1));
                        if (m == NULL) {
                                g.i++;
                                continue;
                        }
                        seq_mid = m; /* the amble below is the same span */
                }
                pre_end = g.i;
                amble_end = g2.i;
                amble_bt = bt;
                c = '{';
                break;
        }

        if (c != '{') {
                /* nothing to expand: whole text literal */
                BRACE_LIST_T* nonnull out = br_alloc(a, sizeof(BRACE_LIST_T));
                out->v = br_alloc(a, sizeof(BRACE_RES_T));
                out->n = 1;
                out->v[0] = *br_res_text(a, s, n);
                return out;
        }

        /* amble: the `}` scan above already covered this exact span */
        size_t astart = pre_end + 1;
        int bt = amble_bt;
        size_t aend = amble_end;
        size_t postb = aend + 1;

        if (!amble_is_clean(a, s + astart, aend - astart)) {
                BRACE_LIST_T* nonnull bad = br_alloc(a, sizeof(BRACE_LIST_T));
                bad->v = br_alloc(a, sizeof(BRACE_RES_T));
                bad->n = 1;
                bad->v[0] = *br_res_text(a, s, n);
                return bad;
        }

        BRACE_LIST_T* nullable mid;
        bool mid_nonempty = false; /* every candidate from mid has text */
        if (bt == BT_SEQ) {
                mid = seq_mid ? seq_mid : expand_seqterm(a, s + astart, aend - astart);
                if (mid == NULL) {
                        BRACE_LIST_T* nonnull out = br_alloc(a, sizeof(BRACE_LIST_T));
                        out->v = br_alloc(a, sizeof(BRACE_RES_T));
                        out->n = 1;
                        out->v[0] = *br_res_text(a, s, n);
                        return out;
                }
                mid_nonempty = true; /* sequence terms are never empty */
        } else {
                mid = expand_amble(a, s + astart, aend - astart);
                if (mid == NULL)
                        return NULL;
        }

        BRACE_LIST_T* nonnull pre = br_alloc(a, sizeof(BRACE_LIST_T));
        pre->v = br_alloc(a, sizeof(BRACE_RES_T));
        pre->n = 1;
        pre->v[0] = *br_res_text(a, s, pre_end);

        BRACE_LIST_T* nullable post;
        if (postb < n) {
                post = br_expand(a, s + postb, n - postb, 0);
                if (post == NULL)
                        return NULL;
        } else {
                post = br_alloc(a, sizeof(BRACE_LIST_T));
                post->v = br_alloc(a, sizeof(BRACE_RES_T));
                post->n = 1;
                post->v[0] = *br_res_text(a, s + postb, 0);
        }

        /* pre x mid, then x post. An empty side is the identity here, so
         * reuse the other list instead of copying every candidate. */
        BRACE_LIST_T* nonnull pm;
        if (pre->n == 1 && br_res_is_empty(&pre->v[0])) {
                pm = mid;
        } else {
                if (mid->n && pre->n > SIZE_MAX / mid->n) {
                        a->overflow = 1;
                        return NULL;
                }
                size_t total = pre->n * mid->n;
                pm = br_alloc(a, sizeof(BRACE_LIST_T));
                pm->v = br_alloc(a, (total ? total : 1) * sizeof(BRACE_RES_T));
                pm->n = total;
                br_concat_lists(a, pm->v, pre, mid);
                mid_nonempty = false; /* unknown without inspecting */
        }

        BRACE_LIST_T* nonnull out;
        bool out_nonempty = false;
        if (post->n == 1 && br_res_is_empty(&post->v[0])) {
                out = pm;
                out_nonempty = mid_nonempty;
        } else {
                if (post->n && pm->n > SIZE_MAX / post->n) {
                        a->overflow = 1;
                        return NULL;
                }
                size_t total2 = pm->n * post->n;
                out = br_alloc(a, sizeof(BRACE_LIST_T));
                out->v = br_alloc(a, (total2 ? total2 : 1) * sizeof(BRACE_RES_T));
                out->n = total2;
                br_concat_lists(a, out->v, pm, post);
        }
        /* prune only at top level: recursive empty candidates still take
         * part in the cartesian product. Every sequence term is non-empty,
         * so a pure sequence list needs no pruning. */
        if (top && !out_nonempty)
                drop_empty_results(a, out);
        return out;
}

/* ------------------------------------------------------------------ 公共入口 */

/* Lightweight protected-word design: the parser boundary scan has already
 * found strict spans for WORD-embedded main syntax ($(), <(), >(), ${ cmd; }).
 * Brace expansion only skips those spans; it does not re-scan their bodies.
 * The heavier alternative considered was compiling every word to a pre-brace
 * IR with atomic part slots and expanding braces over IR pieces directly. */
char* nonnull* nonnull brace_expand_ex(arena* nonnull a, const char* nonnull text, size_t len,
                                       const brace_span* nullable spans, size_t nspans,
                                       size_t* nonnull n_out)
{
        BRACE_CTX_T ctx = {
            .ast = a,
            .overflow = 0,
            .root = text,
            .spans = spans,
            .nspans = nspans,
        };

        if (!memchr(text, '{', len)) {
                char* nonnull* nonnull out = br_alloc(&ctx, sizeof(char*));
                /* no brace: keep the caller's pointer (no copy, and it
                 * preserves identities for the sub-parse cache) */
                out[0] = (char*)text;
                *n_out = 1;
                return out;
        }

        /* Fast path: the whole text is one `{a..b[..step]}` group. This
         * mirrors what br_expand decides for it: the leading `{` is a real
         * group start (not the whitespace-ignored case), its `}` closes at
         * the end of the text, the amble is clean, comma-free and a valid
         * sequence. The result is the bare sequence list (no prefix or
         * suffix), so it can be written straight into the output array. */
        if (len >= 3 && text[0] == '{' && !brace_blank((unsigned char)text[1]) && text[1] != '}') {
                GOB_T g;
                gob_init(&g, &ctx, text, len, 1);
                int bt = 0;
                int c = gobbler(&g, '}', &bt);
                if (c == '}' && g.i == len - 1 && bt == BT_SEQ &&
                    amble_is_clean(&ctx, text + 1, len - 2)) {
                        char* nonnull* nullable direct = seq_direct(&ctx, text + 1, len - 2, n_out);
                        if (direct)
                                return direct;
                }
        }

        BRACE_LIST_T* nullable r = br_expand(&ctx, text, len, 1);
        if (!r || ctx.overflow) {
                char* nonnull* nonnull out = br_alloc(&ctx, sizeof(char*));
                out[0] = arena_strndup(a, text, len);
                *n_out = 1;
                return out;
        }

        char* nonnull* nonnull out = br_alloc(&ctx, (r->n ? r->n : 1) * sizeof(char*));
        /* single result: avoid 64KB sink chunk for common no-op/{...} literals */
        if (r->n == 1) {
                if (r->v[0].n == 1 && r->v[0].v[0].nul) {
                        out[0] = (char*)r->v[0].v[0].p;
                } else if (r->v[0].n == 1 && r->v[0].v[0].p == text && r->v[0].v[0].len == len) {
                        out[0] = (char*)text;
                } else {
                        size_t total = 0;
                        for (size_t k = 0; k < r->v[0].n; k++)
                                total += r->v[0].v[k].len;
                        char* nonnull buf = br_alloc(&ctx, total + 1);
                        size_t off = 0;
                        for (size_t k = 0; k < r->v[0].n; k++) {
                                memcpy(buf + off, r->v[0].v[k].p, r->v[0].v[k].len);
                                off += r->v[0].v[k].len;
                        }
                        buf[total] = '\0';
                        out[0] = buf;
                }
                *n_out = 1;
                return out;
        }
        BR_SINK_T sink = {.cur = NULL, .left = 0};
        for (size_t i = 0; i < r->n; i++) {
                if (r->v[i].n == 1 && r->v[i].v[0].nul) {
                        /* already a NUL-terminated arena string: reuse it */
                        out[i] = (char*)r->v[i].v[0].p;
                        continue;
                }
                size_t total = 0;
                for (size_t k = 0; k < r->v[i].n; k++)
                        total += r->v[i].v[k].len;
                char* nonnull buf = br_sink_take(&ctx, &sink, total + 1);
                size_t off = 0;
                for (size_t k = 0; k < r->v[i].n; k++) {
                        memcpy(buf + off, r->v[i].v[k].p, r->v[i].v[k].len);
                        off += r->v[i].v[k].len;
                }
                buf[total] = '\0';
                out[i] = buf;
        }
        *n_out = r->n;
        return out;
}

char* nonnull* nonnull brace_expand(arena* nonnull a, const char* nonnull text, size_t len,
                                    size_t* nonnull n_out)
{
        return brace_expand_ex(a, text, len, NULL, 0, n_out);
}
