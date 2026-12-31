// vim: set sw=8 ts=8 et:
#include "pattern.h"

#include <assert.h>

static const char* nullable match_seq_ex(pat p, const char* nonnull s, const char* nonnull send,
                                         int extglob, int depth, int longest);
static int match_seq(pat p, const char* nonnull s, const char* nonnull send, int extglob,
                     int depth);

/* one-shot matching: skip the DP when its state count would be huge. The
 * recursive matcher is linear for typical patterns; the DP only pays off
 * when it avoids backtracking. */
#define FPAT_ONESHOT_MAX ((size_t)16 << 20)

typedef struct {
        const sh_pat* nonnull cp;
        const char* nonnull subj;
        size_t total;
        size_t* nullable bd; /* char boundaries; NULL for ASCII */
        size_t nb;           /* boundary count, nb >= 1 */
        int ascii;
        size_t bd_in[FPAT_INLINE];
} fpat;

static int ensure_units(sh_pat* nonnull cp);
static int pat_plain_literal(pat p, int extglob);
static int has_extglob_group(pat p);
static int pat_has_star(pat p);

static pat pat_sub(pat p, size_t off, size_t len)
{
        return (pat){p.s + off, p.q + off, len};
}

static int char_class_match(const char* nonnull cls, wchar_t c)
{
        if (!strcmp(cls, "alpha"))
                return iswalpha(c);
        if (!strcmp(cls, "digit"))
                return iswdigit(c);
        if (!strcmp(cls, "alnum"))
                return iswalnum(c);
        if (!strcmp(cls, "upper"))
                return iswupper(c);
        if (!strcmp(cls, "lower"))
                return iswlower(c);
        if (!strcmp(cls, "space"))
                return iswspace(c);
        if (!strcmp(cls, "blank"))
                return c == L' ' || c == L'\t';
        if (!strcmp(cls, "punct"))
                return iswpunct(c);
        if (!strcmp(cls, "xdigit"))
                return iswxdigit(c);
        if (!strcmp(cls, "cntrl"))
                return iswcntrl(c);
        if (!strcmp(cls, "graph"))
                return iswgraph(c);
        if (!strcmp(cls, "print"))
                return iswprint(c);
        if (!strcmp(cls, "ascii"))
                return c >= 0 && c < 128;
        if (!strcmp(cls, "word"))
                return iswalnum(c) || c == '_';
        return 0;
}

/* skip a bracket expression starting at i (points at '['); returns index after ']' */
static size_t skip_bracket(pat p, size_t i)
{
        i++;
        if (i < p.len && !p.q[i] && (p.s[i] == '!' || p.s[i] == '^'))
                i++;
        if (i < p.len && !p.q[i] && p.s[i] == ']')
                i++;
        while (i < p.len) {
                if (!p.q[i] && p.s[i] == ']')
                        return i + 1;
                if (!p.q[i] && p.s[i] == '[' && i + 1 < p.len && p.s[i + 1] == ':') {
                        size_t j = i + 2;
                        while (j + 1 < p.len && !(p.s[j] == ':' && p.s[j + 1] == ']'))
                                j++;
                        if (j + 1 < p.len) {
                                i = j + 2;
                                continue;
                        }
                }
                i++;
        }
        return i;
}

static size_t decode_wc(const char* nonnull s, wchar_t* nonnull wc)
{
        if ((unsigned char)*s < 0x80) { /* ASCII: no locale call */
                *wc = (unsigned char)*s;
                return *s ? 1 : 0;
        }
        mbstate_t st;
        memset(&st, 0, sizeof(st));
        size_t r = mbrtowc(wc, s, MB_CUR_MAX, &st);
        if (r == (size_t)-1 || r == (size_t)-2 || r == 0) {
                *wc = (unsigned char)*s;
                return *s ? 1 : 0;
        }
        return r;
}

/* decode one character from [s, send) */
static size_t decode_wc_n(const char* nonnull s, const char* nonnull send, wchar_t* nonnull wc)
{
        if (s >= send) {
                *wc = 0;
                return 0;
        }
        if ((unsigned char)*s < 0x80) { /* ASCII: no locale call */
                *wc = (unsigned char)*s;
                return 1;
        }
        size_t avail = (size_t)(send - s);
        mbstate_t st;
        memset(&st, 0, sizeof(st));
        size_t r = mbrtowc(wc, s, avail < MB_CUR_MAX ? avail : MB_CUR_MAX, &st);
        if (r == (size_t)-1 || r == (size_t)-2 || r == 0) {
                *wc = (unsigned char)*s;
                return 1;
        }
        return r;
}

/* one multibyte character, clamped to the end of the subject */
static size_t char_bytes(const char* nonnull s, const char* nonnull send)
{
        if (*s && (unsigned char)*s < 0x80) /* ASCII: no locale call */
                return 1;
        size_t cb = mb_char_bytes(s);
        if (s + cb > send)
                cb = 1;
        return cb;
}

/* parse a bracket expression (p.s[0] == '[') against wc; returns the pattern
 * bytes consumed through ']' or SIZE_MAX if malformed. *matched_out gets the
 * negation-applied result. */
static size_t bracket_parse(pat p, wchar_t wc, int* nonnull matched_out)
{
        size_t i = 1;
        int neg = 0;
        if (i < p.len && !p.q[i] && (p.s[i] == '!' || p.s[i] == '^')) {
                neg = 1;
                i++;
        }

        int matched = 0, first = 1;
        while (i < p.len && (first || !(!p.q[i] && p.s[i] == ']'))) {
                first = 0;
                if (i + 1 < p.len && !p.q[i] && p.s[i] == '[' &&
                    (p.s[i + 1] == '.' || p.s[i + 1] == '=')) {
                        /* collating element [.x.] / equivalence class [=x=] */
                        char kind = p.s[i + 1];
                        size_t j = i + 2;
                        while (j + 1 < p.len && !(p.s[j] == kind && p.s[j + 1] == ']'))
                                j++;
                        if (j + 1 < p.len) {
                                wchar_t cw;
                                size_t cwlen = decode_wc(p.s + i + 2, &cw);
                                size_t clen = j - (i + 2);
                                if (clen == cwlen && cw == wc)
                                        matched = 1;
                                i = j + 2;
                                continue;
                        }
                }
                if (i + 1 < p.len && !p.q[i] && p.s[i] == '[' && p.s[i + 1] == ':') {
                        size_t j = i + 2;
                        while (j + 1 < p.len && !(p.s[j] == ':' && p.s[j + 1] == ']'))
                                j++;
                        if (j + 1 < p.len) {
                                size_t nlen = j - (i + 2);
                                char cls[32];
                                if (nlen < sizeof(cls)) {
                                        memcpy(cls, p.s + i + 2, nlen);
                                        cls[nlen] = 0;
                                        if (char_class_match(cls, wc))
                                                matched = 1;
                                }
                                i = j + 2;
                                continue;
                        }
                }
                wchar_t lo;
                size_t llen = decode_wc(p.s + i, &lo);
                if (llen == 0)
                        llen = 1;
                i += llen;
                if (i + 1 < p.len && !p.q[i] && p.s[i] == '-' &&
                    !(!p.q[i + 1] && p.s[i + 1] == ']')) {
                        i++;
                        wchar_t hi;
                        size_t hlen = decode_wc(p.s + i, &hi);
                        if (hlen == 0)
                                hlen = 1;
                        i += hlen;
                        if (wc >= lo && wc <= hi)
                                matched = 1;
                } else if (wc == lo) {
                        matched = 1;
                }
        }
        if (i >= p.len || p.q[i] || p.s[i] != ']')
                return SIZE_MAX;
        i++;
        *matched_out = neg ? !matched : matched;
        return i;
}

/* returns 1 matched (advances *pp and *spp), 0 not matched, -1 malformed */
static int match_bracket(pat* nonnull pp, const char* nonnull* nonnull spp,
                         const char* nonnull send)
{
        pat p = *pp;
        const char* nonnull s = *spp;
        wchar_t wc;
        size_t wlen = decode_wc_n(s, send, &wc);
        if (wlen == 0)
                return 0;
        int matched = 0;
        size_t consumed = bracket_parse(p, wc, &matched);
        if (consumed == SIZE_MAX)
                return -1;
        if (!matched)
                return 0;
        *pp = pat_sub(p, consumed, p.len - consumed);
        *spp = s + wlen;
        return 1;
}

/* find matching ')' for '(' at open_idx; SIZE_MAX if not found */
static size_t find_group_close(pat p, size_t open_idx)
{
        int depth = 0;
        for (size_t i = open_idx; i < p.len; i++) {
                if (p.q[i])
                        continue;
                char c = p.s[i];
                if (c == '\\' && i + 1 < p.len) {
                        i++;
                        continue;
                }
                if (c == '[') {
                        i = skip_bracket(p, i) - 1;
                        continue;
                }
                if (c == '(') {
                        depth++;
                } else if (c == ')') {
                        depth--;
                        if (depth == 0)
                                return i;
                }
        }
        return SIZE_MAX;
}

/* find next top-level '|' in [a, close); returns close if none */
static size_t next_alt(pat g, size_t a, size_t close)
{
        int depth = 0;
        size_t i = a;
        while (i < close) {
                if (g.q[i]) {
                        i++;
                        continue;
                }
                char c = g.s[i];
                if (c == '\\') {
                        i += 2;
                        continue;
                }
                if (c == '[') {
                        i = skip_bracket(g, i);
                        continue;
                }
                if (c == '(') {
                        depth++;
                } else if (c == ')') {
                        depth--;
                } else if (c == '|' && depth == 0) {
                        return i;
                }
                i++;
        }
        return close;
}

static const char* nullable max_pos(const char* nullable a, const char* nullable b)
{
        if (!a)
                return b;
        if (!b)
                return a;
        return a > b ? a : b;
}

static int alt_matches_prefix(pat g, size_t open, size_t close, const char* nonnull s,
                              const char* nonnull send, int extglob, int depth)
{
        size_t a = open + 1;
        while (a <= close) {
                size_t b = next_alt(g, a, close);
                pat alt = pat_sub(g, a, b - a);
                if (match_seq_ex(alt, s, send, extglob, depth + 1, 0))
                        return 1;
                a = b + 1;
        }
        return 0;
}

static const char* nullable match_repeat(pat g, size_t open, size_t close, pat rest,
                                         const char* nonnull s, const char* nonnull send,
                                         int extglob, int depth, int min, int longest)
{
        if (depth > 4096)
                return NULL;
        const char* nullable best = NULL;
        if (min == 0) {
                best = match_seq_ex(rest, s, send, extglob, depth + 1, longest);
                if (best && (!longest || best == send))
                        return best;
        }
        size_t k = 0;
        while (s + k < send) {
                k += char_bytes(s + k, send);
                if (!alt_matches_prefix(g, open, close, s, s + k, extglob, depth))
                        continue;
                const char* nullable r =
                    match_repeat(g, open, close, rest, s + k, send, extglob, depth + 1, 0, longest);
                best = max_pos(best, r);
                if (best == send)
                        return best;
        }
        return best;
}

static const char* nullable match_group(pat p, size_t gi, const char* nonnull s,
                                        const char* nonnull send, int extglob, int depth,
                                        int longest)
{
        char kind = p.s[gi];
        size_t open = gi + 1;
        size_t close = find_group_close(p, open);
        if (close == SIZE_MAX)
                return NULL; /* malformed: treat as no match */
        pat rest = pat_sub(p, close + 1, p.len - close - 1);

        if (kind == '@' || kind == '?') {
                const char* nullable best = NULL;
                if (kind == '?')
                        best = match_seq_ex(rest, s, send, extglob, depth + 1, longest);
                if (best == send)
                        return best;
                char s_stack[257];
                unsigned char q_stack[257];
                int heap = p.len > 256;
                char* nonnull cs = heap ? xmalloc(p.len + 1) : s_stack;
                unsigned char* nonnull cq = heap ? xmalloc(p.len + 1) : q_stack;
                size_t a = open + 1;
                while (a <= close) {
                        size_t b = next_alt(p, a, close);
                        size_t alen = b - a;
                        size_t clen = alen + rest.len;
                        memcpy(cs, p.s + a, alen);
                        memcpy(cq, p.q + a, alen);
                        memcpy(cs + alen, rest.s, rest.len);
                        memcpy(cq + alen, rest.q, rest.len);
                        cs[clen] = 0;
                        cq[clen] = 0;
                        pat cat = {cs, cq, clen};
                        const char* nullable r =
                            match_seq_ex(cat, s, send, extglob, depth + 1, longest);
                        best = max_pos(best, r);
                        if (best == send)
                                break;
                        a = b + 1;
                }
                if (heap) {
                        free(cs);
                        free(cq);
                }
                return best;
        }
        if (kind == '*')
                return match_repeat(p, open, close, rest, s, send, extglob, depth, 0, longest);
        if (kind == '+') {
                const char* nullable best = NULL;
                size_t k = 0;
                while (s + k < send) {
                        k += char_bytes(s + k, send);
                        if (!alt_matches_prefix(p, open, close, s, s + k, extglob, depth))
                                continue;
                        const char* nullable r = match_repeat(p, open, close, rest, s + k, send,
                                                              extglob, depth + 1, 0, longest);
                        best = max_pos(best, r);
                        if (best == send)
                                return best;
                }
                return best;
        }
        if (kind == '!') {
                const char* nullable best = NULL;
                size_t k = 0;
                for (;;) {
                        if (!alt_matches_prefix(p, open, close, s, s + k, extglob, depth)) {
                                const char* nullable r =
                                    match_seq_ex(rest, s + k, send, extglob, depth + 1, longest);
                                best = max_pos(best, r);
                                if (best == send)
                                        return best;
                        }
                        if (s + k >= send)
                                break;
                        k += char_bytes(s + k, send);
                }
                return best;
        }
        return NULL;
}

static const char* nullable match_seq_ex(pat p, const char* nonnull s, const char* nonnull send,
                                         int extglob, int depth, int longest)
{
        if (depth > 4096)
                return NULL;
        size_t i = 0;
        while (i < p.len) {
                if (p.q[i]) {
                        if (s >= send || *s != p.s[i])
                                return NULL;
                        s++;
                        i++;
                        continue;
                }
                char c = p.s[i];
                if (c == '\\' && i + 1 < p.len) {
                        i++;
                        if (s >= send || *s != p.s[i])
                                return NULL;
                        s++;
                        i++;
                        continue;
                }
                if (extglob && (c == '?' || c == '*' || c == '+' || c == '@' || c == '!') &&
                    i + 1 < p.len && !p.q[i + 1] && p.s[i + 1] == '(')
                        return match_group(p, i, s, send, extglob, depth, longest);
                if (c == '?') {
                        if (s >= send)
                                return NULL;
                        s += char_bytes(s, send);
                        i++;
                        continue;
                }
                if (c == '*') {
                        while (i < p.len && !p.q[i] && p.s[i] == '*')
                                i++;
                        pat rest = pat_sub(p, i, p.len - i);
                        const char* nullable best = NULL;
                        for (const char* nonnull t = s;;) {
                                const char* nullable r =
                                    match_seq_ex(rest, t, send, extglob, depth + 1, longest);
                                best = max_pos(best, r);
                                if (best == send)
                                        return best;
                                if (t >= send)
                                        return best;
                                t += char_bytes(t, send);
                        }
                }
                if (c == '[') {
                        pat pp = pat_sub(p, i, p.len - i);
                        const char* nonnull sp = s;
                        int r = match_bracket(&pp, &sp, send);
                        if (r < 0) {
                                if (s >= send || *s != '[')
                                        return NULL;
                                s += char_bytes(s, send);
                                i++;
                                continue;
                        }
                        if (!r)
                                return NULL;
                        i = p.len - pp.len;
                        s = sp;
                        continue;
                }
                if (s >= send || *s != c)
                        return NULL;
                s++;
                i++;
        }
        if (longest)
                return s;
        return s == send ? send : NULL;
}

static int match_seq(pat p, const char* nonnull s, const char* nonnull send, int extglob,
                     int depth)
{
        return match_seq_ex(p, s, send, extglob, depth, 0) != NULL;
}

/* ================= linear matcher for plain globs =================
 *
 * match_seq() backtracks over every subject boundary for '*', so matching a
 * pattern at every offset of a long subject (which parameter expansion does)
 * is quadratic. Patterns without extglob groups are compiled to a flat unit
 * list and matched with a DP over (unit, character boundary): O(units *
 * subject characters), and one pass answers every offset. Extglob patterns
 * keep the recursive matcher. */

/* boundaries of the subject into f, inline when they fit */
static inline size_t fpat_bd(const fpat* nonnull f, size_t b)
{
        return f->bd ? f->bd[b] : b;
}

static void fpat_boundaries(fpat* nonnull f, const char* nonnull s, size_t n, int ascii)
{
        if (ascii) {
                f->bd = NULL;
                f->nb = n + 1;
                return;
        }
        const char* nonnull send = s + n;
        size_t k = 0;
        for (const char* p = s; p < send; k++)
                p += char_bytes(p, send);
        size_t nb = k + 1;
        size_t* nonnull bd = nb <= FPAT_INLINE ? f->bd_in : xmalloc(nb * sizeof(size_t));
        bd[0] = 0;
        size_t off = 0;
        for (size_t i = 0; i < k; i++) {
                off += char_bytes(s + off, send);
                bd[i + 1] = off;
        }
        f->bd = bd;
        f->nb = nb;
}

static size_t* nonnull boundary_table(const char* nonnull s, size_t n, size_t* nonnull nb_out)
{
        const char* nonnull send = s + n;
        int ascii = 1;
        for (size_t i = 0; i < n; i++)
                if ((unsigned char)s[i] >= 0x80) {
                        ascii = 0;
                        break;
                }
        if (ascii) { /* one byte per character: boundaries are the offsets */
                size_t* nonnull bd = xmalloc((n + 1) * sizeof(size_t));
                for (size_t i = 0; i <= n; i++)
                        bd[i] = i;
                *nb_out = n + 1;
                return bd;
        }
        size_t k = 0;
        for (const char* p = s; p < send; k++)
                p += char_bytes(p, send);
        size_t* nonnull bd = xmalloc((k + 1) * sizeof(size_t));
        bd[0] = 0;
        size_t off = 0;
        for (size_t i = 0; i < k; i++) {
                off += char_bytes(s + off, send);
                bd[i + 1] = off;
        }
        *nb_out = k + 1;
        return bd;
}

static size_t bd_index(const size_t* nonnull bd, size_t nb, size_t off)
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

static void fpat_subject_free(fpat* nonnull f)
{
        if (f->bd && f->bd != f->bd_in)
                free(f->bd);
}

void sh_pat_free(sh_pat* nonnull cp)
{
        if (cp->u != cp->u_in)
                free(cp->u);
        if (cp->lit != cp->lit_in)
                free(cp->lit);
        cp->u = cp->u_in;
        cp->lit = cp->lit_in;
}

void sh_pat_init(sh_pat* nonnull cp, const char* nonnull pattern,
                 const unsigned char* nonnull qmask, int extglob)
{
        memset(cp, 0, sizeof(*cp));
        cp->p = (pat){pattern, qmask, strlen(pattern)};
        cp->extglob = extglob;
        cp->plain_literal = pat_plain_literal(cp->p, extglob);
        cp->has_extglob = has_extglob_group(cp->p);
        cp->has_star = pat_has_star(cp->p);
        cp->u = cp->u_in;
        cp->lit = cp->lit_in;
}

/* number of characters in [s, s+n), requiring well-formed multibyte text */
static int lit_char_count(const char* nonnull s, size_t n, size_t* nonnull count_out)
{
        int ascii = 1;
        for (size_t i = 0; i < n; i++)
                if ((unsigned char)s[i] >= 0x80) {
                        ascii = 0;
                        break;
                }
        if (ascii) { /* one byte per character */
                *count_out = n;
                return 1;
        }
        mbstate_t st;
        memset(&st, 0, sizeof(st));
        size_t count = 0, i = 0;
        while (i < n) {
                wchar_t wc;
                size_t r = mbrtowc(&wc, s + i, n - i, &st);
                if (r == (size_t)-1 || r == (size_t)-2 || r == 0)
                        return 0;
                i += r;
                count++;
        }
        *count_out = count;
        return 1;
}

/* an unquoted extglob operator followed by '(' forces match_seq() */
static int has_extglob_group(pat p)
{
        for (size_t i = 0; i + 1 < p.len; i++) {
                if (p.q[i] || p.q[i + 1])
                        continue;
                if (strchr("?*+@!", p.s[i]) && p.s[i + 1] == '(')
                        return 1;
        }
        return 0;
}

/* does the pattern contain an unquoted, unescaped '*'? */
static int pat_has_star(pat p)
{
        for (size_t i = 0; i < p.len; i++) {
                if (p.q[i])
                        continue;
                if (p.s[i] == '\\' && i + 1 < p.len) {
                        i++;
                        continue;
                }
                if (p.s[i] == '*')
                        return 1;
        }
        return 0;
}

static int ensure_units(sh_pat* nonnull cp)
{
        if (cp->units)
                return cp->units > 0;
        pat p = cp->p;
        int extglob = cp->extglob;
        cp->u = p.len + 1 <= FPAT_INLINE ? cp->u_in : xmalloc((p.len + 1) * sizeof(unit));
        cp->lit = p.len <= FPAT_INLINE ? cp->lit_in : xmalloc(p.len + 1);
        cp->nu = 0;
        size_t nlit = 0;
        size_t stars = 0;
        size_t i = 0;
        while (i < p.len) {
                char c = p.s[i];
                if (!p.q[i] && extglob && strchr("?*+@!", c) && i + 1 < p.len &&
                    !p.q[i + 1] && p.s[i + 1] == '(') {
                        goto fail;
                } else if (!p.q[i] && c == '?') {
                        cp->u[cp->nu++] = (unit){.kind = U_ANY, .off = i};
                        i++;
                        continue;
                } else if (!p.q[i] && c == '*') {
                        size_t j = i;
                        while (j < p.len && !p.q[j] && p.s[j] == '*')
                                j++;
                        cp->u[cp->nu++] = (unit){.kind = U_STAR, .off = i};
                        i = j;
                        stars++;
                        continue;
                } else if (!p.q[i] && c == '[') {
                        int dummy = 0;
                        pat bp = pat_sub(p, i, p.len - i);
                        size_t consumed = bracket_parse(bp, 0, &dummy);
                        if (consumed == SIZE_MAX)
                                goto fail;
                        unit bun = {.kind = U_BRACKET, .off = i};
                        for (int ch = 0; ch < 128; ch++) {
                                int matched = 0;
                                bracket_parse(bp, (wchar_t)ch, &matched);
                                if (matched)
                                        bun.br_ascii[ch >> 3] |= (unsigned char)(1u << (ch & 7));
                        }
                        cp->u[cp->nu++] = bun;
                        i += consumed;
                        continue;
                }
                unit un = {.kind = U_LIT, .off = i, .lit = nlit};
                while (i < p.len) {
                        if (p.q[i]) {
                                cp->lit[nlit++] = p.s[i];
                                i++;
                                continue;
                        }
                        c = p.s[i];
                        if (c == '\\' && i + 1 < p.len) {
                                cp->lit[nlit++] = p.s[i + 1];
                                i += 2;
                                continue;
                        }
                        if (c == '?' || c == '*' || c == '[')
                                break;
                        if (extglob && strchr("?*+@!", c) && i + 1 < p.len && !p.q[i + 1] &&
                            p.s[i + 1] == '(')
                                break;
                        cp->lit[nlit++] = c;
                        i++;
                }
                un.nlit = nlit - un.lit;
                cp->u[cp->nu++] = un;
        }
        if (stars > 4096) /* the recursive matcher's depth limit */
                goto fail;
        cp->lit[nlit] = 0;
        for (size_t k = 0; k < cp->nu; k++) {
                if (cp->u[k].kind != U_LIT)
                        continue;
                if (!lit_char_count(cp->lit + cp->u[k].lit, cp->u[k].nlit, &cp->u[k].nch))
                        goto fail;
        }
        cp->units = 1;
        return 1;
fail:
        if (cp->u != cp->u_in)
                free(cp->u);
        if (cp->lit != cp->lit_in)
                free(cp->lit);
        cp->u = cp->u_in;
        cp->lit = cp->lit_in;
        cp->nu = 0;
        cp->units = -1;
        return 0;
}

static int bytes_ascii(const char* nonnull s, size_t n);

static void fpat_compile_subject(fpat* nonnull f, const sh_pat* nonnull cp,
                                 const char* nonnull subj, size_t n)
{
        memset(f, 0, sizeof(*f));
        f->cp = cp;
        f->subj = subj;
        f->total = n;
        f->ascii = bytes_ascii(subj, n);
        fpat_boundaries(f, subj, n, f->ascii);
}

/* one unit from boundary b; *bnext is the boundary after it */
static int unit_step(const fpat* nonnull f, const unit* nonnull un, size_t b,
                     size_t* nonnull bnext)
{
        switch (un->kind) {
        case U_LIT: {
                if (b + un->nch > f->nb - 1)
                        return 0;
                size_t off = fpat_bd(f, b);
                if (off + un->nlit > f->total)
                        return 0;
                if (memcmp(f->subj + off, f->cp->lit + un->lit, un->nlit))
                        return 0;
                *bnext = b + un->nch;
                return 1;
        }
        case U_ANY:
                if (b + 1 >= f->nb)
                        return 0;
                *bnext = b + 1;
                return 1;
        case U_BRACKET: {
                if (b + 1 >= f->nb)
                        return 0;
                const char* nonnull sp = f->subj + fpat_bd(f, b);
                unsigned char c = (unsigned char)*sp;
                if (c < 0x80) {
                        if (!(un->br_ascii[c >> 3] & (1u << (c & 7))))
                                return 0;
                        *bnext = b + 1;
                        return 1;
                }
                pat pp = pat_sub(f->cp->p, un->off, f->cp->p.len - un->off);
                if (match_bracket(&pp, &sp, f->subj + f->total) != 1)
                        return 0;
                *bnext = b + 1;
                return 1;
        }
        case U_STAR:
                break;
        }
        return 0;
}

/* exact match of the whole pattern against [subj, subj+total) */
static int fpat_exact_full(const fpat* nonnull f)
{
        size_t K = f->nb - 1;
        unsigned char next_s[FPAT_INLINE], cur_s[FPAT_INLINE];
        int small = K + 1 <= FPAT_INLINE;
        unsigned char* next = small ? next_s : xcalloc(K + 1, 1);
        unsigned char* cur = small ? cur_s : xcalloc(K + 1, 1);
        if (small)
                memset(next_s, 0, K + 1), memset(cur_s, 0, K + 1);
        next[K] = 1;
        for (size_t u = f->cp->nu; u-- > 0;) {
                const unit* un = &f->cp->u[u];
                if (un->kind == U_STAR) {
                        int any = 0;
                        for (size_t b = K + 1; b-- > 0;) {
                                any |= next[b];
                                cur[b] = (unsigned char)any;
                        }
                } else {
                        for (size_t b = 0; b <= K; b++) {
                                size_t b2;
                                cur[b] = unit_step(f, un, b, &b2) ? next[b2] : 0;
                        }
                }
                unsigned char* tmp = next;
                next = cur;
                cur = tmp;
        }
        int r = next[0] != 0;
        if (!small) {
                free(next);
                free(cur);
        }
        return r;
}

/* ends[b] = largest boundary index e > b such that the pattern matches
 * [bd[b], bd[e]) exactly, or SIZE_MAX */
static void fpat_longest(const fpat* nonnull f, size_t* nonnull ends)
{
        size_t K = f->nb - 1;
        long long next_s[FPAT_INLINE], cur_s[FPAT_INLINE];
        int small = K + 1 <= FPAT_INLINE;
        long long* next = small ? next_s : xmalloc((K + 1) * sizeof(long long));
        long long* cur = small ? cur_s : xmalloc((K + 1) * sizeof(long long));
        for (size_t b = 0; b <= K; b++)
                next[b] = (long long)b;
        for (size_t u = f->cp->nu; u-- > 0;) {
                const unit* un = &f->cp->u[u];
                if (un->kind == U_STAR) {
                        long long best = -1;
                        for (size_t b = K + 1; b-- > 0;) {
                                if (next[b] > best)
                                        best = next[b];
                                cur[b] = best;
                        }
                } else {
                        for (size_t b = 0; b <= K; b++) {
                                size_t b2;
                                cur[b] = unit_step(f, un, b, &b2) ? next[b2] : -1;
                        }
                }
                long long* tmp = next;
                next = cur;
                cur = tmp;
        }
        for (size_t b = 0; b <= K; b++)
                ends[b] = next[b] >= 0 ? (size_t)next[b] : SIZE_MAX;
        if (!small) {
                free(next);
                free(cur);
        }
}

/* shortest or longest match against a prefix; byte length or SIZE_MAX */
static size_t fpat_prefix(const fpat* nonnull f, int longest)
{
        size_t K = f->nb - 1;
        unsigned char prev_s[FPAT_INLINE], cur_s[FPAT_INLINE];
        int small = K + 1 <= FPAT_INLINE;
        unsigned char* prev = small ? prev_s : xcalloc(K + 1, 1);
        unsigned char* cur = small ? cur_s : xcalloc(K + 1, 1);
        if (small)
                memset(prev_s, 0, K + 1), memset(cur_s, 0, K + 1);
        prev[0] = 1;
        for (size_t u = 0; u < f->cp->nu; u++) {
                const unit* un = &f->cp->u[u];
                memset(cur, 0, K + 1);
                if (un->kind == U_STAR) {
                        int any = 0;
                        for (size_t b = 0; b <= K; b++) {
                                any |= prev[b];
                                cur[b] = (unsigned char)any;
                        }
                } else {
                        for (size_t b = 0; b <= K; b++) {
                                size_t b2;
                                if (unit_step(f, un, b, &b2))
                                        cur[b2] = prev[b];
                        }
                }
                unsigned char* tmp = prev;
                prev = cur;
                cur = tmp;
        }
        size_t best = SIZE_MAX;
        if (longest) {
                for (size_t b = K + 1; b-- > 0;)
                        if (prev[b]) {
                                best = fpat_bd(f, b);
                                break;
                        }
        } else {
                for (size_t b = 0; b <= K; b++)
                        if (prev[b]) {
                                best = fpat_bd(f, b);
                                break;
                        }
        }
        if (!small) {
                free(prev);
                free(cur);
        }
        return best;
}

/* shortest or longest match against a suffix; start offset or SIZE_MAX */
static size_t fpat_suffix(const fpat* nonnull f, int longest)
{
        size_t K = f->nb - 1;
        unsigned char next_s[FPAT_INLINE], cur_s[FPAT_INLINE];
        int small = K + 1 <= FPAT_INLINE;
        unsigned char* next = small ? next_s : xcalloc(K + 1, 1);
        unsigned char* cur = small ? cur_s : xcalloc(K + 1, 1);
        if (small)
                memset(next_s, 0, K + 1), memset(cur_s, 0, K + 1);
        next[K] = 1;
        for (size_t u = f->cp->nu; u-- > 0;) {
                const unit* un = &f->cp->u[u];
                memset(cur, 0, K + 1);
                if (un->kind == U_STAR) {
                        int any = 0;
                        for (size_t b = K + 1; b-- > 0;) {
                                any |= next[b];
                                cur[b] = (unsigned char)any;
                        }
                } else {
                        for (size_t b = 0; b <= K; b++) {
                                size_t b2;
                                if (unit_step(f, un, b, &b2))
                                        cur[b] = next[b2];
                        }
                }
                unsigned char* tmp = next;
                next = cur;
                cur = tmp;
        }
        size_t best = SIZE_MAX;
        if (longest) {
                for (size_t b = 0; b <= K; b++)
                        if (next[b]) {
                                best = fpat_bd(f, b);
                                break;
                        }
        } else {
                for (size_t b = K + 1; b-- > 0;)
                        if (next[b]) {
                                best = fpat_bd(f, b);
                                break;
                        }
        }
        if (!small) {
                free(next);
                free(cur);
        }
        return best;
}

/* recursive fallbacks for extglob patterns */
static size_t slow_prefix(pat p, const char* nonnull str, size_t n, int extglob, int longest)
{
        if (longest) {
                const char* nullable e = match_seq_ex(p, str, str + n, extglob, 0, 1);
                return e ? (size_t)(e - str) : SIZE_MAX;
        }
        size_t nb;
        size_t* nonnull bd = boundary_table(str, n, &nb);
        size_t best = SIZE_MAX;
        for (size_t i = 0; i < nb; i++)
                if (match_seq(p, str, str + bd[i], extglob, 0)) {
                        best = bd[i];
                        break;
                }
        free(bd);
        return best;
}

static size_t slow_suffix(pat p, const char* nonnull str, size_t n, int extglob, int longest)
{
        size_t nb;
        size_t* nonnull bd = boundary_table(str, n, &nb);
        size_t best = SIZE_MAX;
        if (longest) {
                for (size_t i = 0; i < nb; i++)
                        if (match_seq(p, str + bd[i], str + n, extglob, 0)) {
                                best = bd[i];
                                break;
                        }
        } else {
                for (size_t i = nb; i-- > 0;)
                        if (match_seq(p, str + bd[i], str + n, extglob, 0)) {
                                best = bd[i];
                                break;
                        }
        }
        free(bd);
        return best;
}

/* no quoting, no escapes, no magic: the raw pattern bytes are the literal */
static int pat_plain_literal(pat p, int extglob)
{
        for (size_t i = 0; i < p.len; i++) {
                if (p.q[i])
                        continue;
                char c = p.s[i];
                if (c == '\\' || c == '*' || c == '?' || c == '[')
                        return 0;
                if (extglob && (c == '+' || c == '@' || c == '!') && i + 1 < p.len &&
                    !p.q[i + 1] && p.s[i + 1] == '(')
                        return 0;
        }
        return 1;
}

/* every byte a single-byte character: byte offsets are character boundaries */
static int bytes_ascii(const char* nonnull s, size_t n)
{
        for (size_t i = 0; i < n; i++)
                if ((unsigned char)s[i] >= 0x80)
                        return 0;
        return 1;
}

/* exact match for PLAIN LITERAL surrounded by unquoted stars, the most common
 * patterns in tests: [*]LIT[*]. Returns 1 and stores the result in *out when it
 * applies, 0 to fall through to the DP. */
static int match_star_literal(pat p, const char* nonnull str, size_t n, int extglob, int* nonnull out)
{
        size_t lo = 0, hi = p.len;
        int lead = 0, trail = 0;
        while (lo < hi && !p.q[lo] && p.s[lo] == '*') {
                lo++;
                lead = 1;
        }
        if (lead && extglob && lo < p.len && !p.q[lo] && p.s[lo] == '(')
                return 0; /* the star is an extglob operator, not a plain glob */
        while (hi > lo && !p.q[hi - 1] && p.s[hi - 1] == '*') {
                hi--;
                trail = 1;
        }
        if (!lead && !trail)
                return 0;
        pat core = pat_sub(p, lo, hi - lo);
        if (!pat_plain_literal(core, extglob))
                return 0;
        if (lead && !bytes_ascii(str, n))
                return 0; /* the star must land on a character boundary */
        if (lead && trail) {
                *out = core.len == 0 || memmem(str, n, core.s, core.len) != NULL;
        } else if (lead) {
                *out = n >= core.len && !memcmp(str + n - core.len, core.s, core.len);
        } else {
                *out = n >= core.len && !memcmp(str, core.s, core.len);
        }
        return 1;
}

int sh_pat_match_n(sh_pat* nonnull cp, const char* nonnull str, size_t n)
{
        pat p = cp->p;
        int extglob = cp->extglob;
        int fast;
        if (match_star_literal(p, str, n, extglob, &fast))
                return fast;
        if (cp->has_extglob || !cp->has_star || (p.len && n > FPAT_ONESHOT_MAX / p.len))
                return match_seq(p, str, str + n, extglob, 0);
        if (ensure_units(cp)) {
                fpat f;
                fpat_compile_subject(&f, cp, str, n);
                int r = fpat_exact_full(&f);
                fpat_subject_free(&f);
                return r;
        }
        return match_seq(p, str, str + n, extglob, 0);
}

int sh_pat_match(sh_pat* nonnull cp, const char* nonnull str)
{
        return sh_pat_match_n(cp, str, strlen(str));
}

size_t sh_pat_prefix_len(sh_pat* nonnull cp, const char* nonnull str, size_t n, int longest)
{
        pat p = cp->p;
        if (cp->plain_literal && bytes_ascii(str, n)) {
                if (p.len > n || memcmp(str, p.s, p.len))
                        return SIZE_MAX;
                (void)longest; /* a literal prefix has a single length */
                return p.len;
        }
        if (ensure_units(cp)) {
                fpat f;
                fpat_compile_subject(&f, cp, str, n);
                size_t r = fpat_prefix(&f, longest);
                fpat_subject_free(&f);
                return r;
        }
        return slow_prefix(p, str, n, cp->extglob, longest);
}

size_t sh_pat_suffix_start(sh_pat* nonnull cp, const char* nonnull str, size_t n, int longest)
{
        pat p = cp->p;
        if (cp->plain_literal && bytes_ascii(str, n)) {
                if (p.len > n || memcmp(str + n - p.len, p.s, p.len))
                        return SIZE_MAX;
                (void)longest; /* a literal suffix has a single length */
                return n - p.len;
        }
        if (ensure_units(cp)) {
                fpat f;
                fpat_compile_subject(&f, cp, str, n);
                size_t r = fpat_suffix(&f, longest);
                fpat_subject_free(&f);
                return r;
        }
        return slow_suffix(p, str, n, cp->extglob, longest);
}

void sh_pat_longest_all(sh_pat* nonnull cp, const char* nonnull str, size_t n,
                        const size_t* nullable bd, size_t nb, size_t* nonnull ends)
{
        pat p = cp->p;
        if (ensure_units(cp)) {
                fpat f;
                fpat_compile_subject(&f, cp, str, n);
                fpat_longest(&f, ends);
                fpat_subject_free(&f);
                return;
        }
        if (!bd) {
                for (size_t b = 0; b <= n; b++) {
                        ends[b] = SIZE_MAX;
                        const char* nullable e =
                            match_seq_ex(p, str + b, str + n, cp->extglob, 0, 1);
                        if (e && (size_t)(e - str) > b)
                                ends[b] = (size_t)(e - str);
                }
                return;
        }
        for (size_t b = 0; b < nb; b++) {
                ends[b] = SIZE_MAX;
                const char* nullable e =
                    match_seq_ex(p, str + bd[b], str + n, cp->extglob, 0, 1);
                if (!e)
                        continue;
                size_t idx = bd_index(bd, nb, (size_t)(e - str));
                if (idx != SIZE_MAX && idx > b)
                        ends[b] = idx;
        }
}

/* Shared compile+match wrapper for sh_match_n / sh_match_extglob_n.
 *
 * bash decides whether extended pattern operators (?(...), *(...), +(...),
 * @(...), !(...)) are active from context: shopt -s extglob enables them for
 * word/[[ ]] matching (parse-time and expansion-time patterns), while case
 * patterns and some patterns built before the option was set stay plain.
 * The only difference between the two entry points is that sh_pat_init
 * flag; everything else (compile, match, release the temporary sh_pat
 * unit/lit buffers) is identical.
 *
 * Resources: sh_pat is stack-local, its dynamic buffers are freed by
 * sh_pat_free before return; no allocation escapes. */
static int match_n_flags(const char* nonnull pattern, const unsigned char* nonnull qmask,
                         const char* nonnull str, size_t n, int extglob)
{
        assert(pattern && qmask && str);
        sh_pat cp;
        sh_pat_init(&cp, pattern, qmask, extglob);
        int r = sh_pat_match_n(&cp, str, n);
        sh_pat_free(&cp);
        return r;
}

int sh_match_extglob_n(const char* nonnull pattern, const unsigned char* nonnull qmask,
                       const char* nonnull str, size_t n)
{
        return match_n_flags(pattern, qmask, str, n, 1);
}

int sh_match_n(const char* nonnull pattern, const unsigned char* nonnull qmask,
               const char* nonnull str, size_t n)
{
        return match_n_flags(pattern, qmask, str, n, 0);
}

/* Shared wrapper for prefix/suffix pattern searches.
 *
 * ${x#pat}/${x##pat} and ${x%pat}/${x%%pat} (POSIX 2.6.2) differ only in
 * direction and whether the match is shortest or longest: PREFIX=1 calls
 * sh_pat_prefix_len, PREFIX=0 calls sh_pat_suffix_start; LONGEST carries
 * the ##/%% choice.  Both compile the pattern with EXTGLOB and release
 * the temporary sh_pat buffers before returning.
 *
 * Resources: sh_pat is stack-local, freed by sh_pat_free; no allocation
 * escapes. */
static size_t match_edge(const char* nonnull pattern, const unsigned char* nonnull qmask,
                         const char* nonnull str, size_t n, int extglob, int longest,
                         int prefix)
{
        assert(pattern && qmask && str);
        sh_pat cp;
        sh_pat_init(&cp, pattern, qmask, extglob);
        size_t r = prefix ? sh_pat_prefix_len(&cp, str, n, longest)
                          : sh_pat_suffix_start(&cp, str, n, longest);
        sh_pat_free(&cp);
        return r;
}

size_t sh_match_prefix_len(const char* nonnull pattern, const unsigned char* nonnull qmask,
                           const char* nonnull str, size_t n, int extglob, int longest)
{
        return match_edge(pattern, qmask, str, n, extglob, longest, 1);
}

size_t sh_match_suffix_start(const char* nonnull pattern, const unsigned char* nonnull qmask,
                             const char* nonnull str, size_t n, int extglob, int longest)
{
        return match_edge(pattern, qmask, str, n, extglob, longest, 0);
}

void sh_match_longest_all(const char* nonnull pattern, const unsigned char* nonnull qmask,
                          const char* nonnull str, size_t n, const size_t* nonnull bd,
                          size_t nb, int extglob, size_t* nonnull ends)
{
        assert(pattern && qmask && str && bd && ends);
        sh_pat cp;
        sh_pat_init(&cp, pattern, qmask, extglob);
        sh_pat_longest_all(&cp, str, n, bd, nb, ends);
        sh_pat_free(&cp);
}

int sh_match_extglob(const char* nonnull pattern, const unsigned char* nonnull qmask,
                     const char* nonnull str)
{
        return sh_match_extglob_n(pattern, qmask, str, strlen(str));
}

int sh_match(const char* nonnull pattern, const unsigned char* nonnull qmask,
             const char* nonnull str)
{
        return sh_match_n(pattern, qmask, str, strlen(str));
}
