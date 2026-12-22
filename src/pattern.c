// vim: set sw=8 ts=8 et:
#include "pattern.h"

#include <assert.h>

typedef struct pat {
        const char* nonnull s;
        const unsigned char* nonnull q;
        size_t len;
} pat;

static int match_seq(pat p, const char* nonnull s, const char* nonnull send, int extglob,
                     int depth);

static pat pat_sub(pat p, size_t off, size_t len)
{
        return (pat){p.s + off, p.q + off, len};
}

static pat pat_cat(pat a, pat b)
{
        size_t n = a.len + b.len;
        char* nonnull s = xmalloc(n + 1);
        unsigned char* nonnull q = xmalloc(n + 1);
        memcpy(s, a.s, a.len);
        memcpy(s + a.len, b.s, b.len);
        s[n] = 0;
        memcpy(q, a.q, a.len);
        memcpy(q + a.len, b.q, b.len);
        q[n] = 0;
        return (pat){s, q, n};
}

static void pat_free(pat p)
{
        free((void*)p.s);
        free((void*)p.q);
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
        size_t cb = mb_char_bytes(s);
        if (s + cb > send)
                cb = 1;
        return cb;
}

/* returns 1 matched (advances *pp and *spp), 0 not matched, -1 malformed */
static int match_bracket(pat* nonnull pp, const char* nonnull* nonnull spp,
                         const char* nonnull send)
{
        pat p = *pp;
        const char* nonnull s = *spp;
        size_t i = 1;
        int neg = 0;
        if (i < p.len && !p.q[i] && (p.s[i] == '!' || p.s[i] == '^')) {
                neg = 1;
                i++;
        }
        wchar_t wc;
        size_t wlen = decode_wc_n(s, send, &wc);
        if (wlen == 0)
                return 0;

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
                return -1;
        i++;
        int r = neg ? !matched : matched;
        if (!r)
                return 0;
        *pp = pat_sub(p, i, p.len - i);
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

static int exact_match(pat alt, const char* nonnull s, const char* nonnull send, int extglob,
                       int depth)
{
        return match_seq(alt, s, send, extglob, depth + 1);
}

static int alt_matches_prefix(pat g, size_t open, size_t close, const char* nonnull s,
                              const char* nonnull send, int extglob, int depth)
{
        size_t a = open + 1;
        while (a <= close) {
                size_t b = next_alt(g, a, close);
                pat alt = pat_sub(g, a, b - a);
                if (exact_match(alt, s, send, extglob, depth))
                        return 1;
                a = b + 1;
        }
        return 0;
}

static int match_repeat(pat g, size_t open, size_t close, pat rest, const char* nonnull s,
                        const char* nonnull send, int extglob, int depth, int min)
{
        if (depth > 4096)
                return 0;
        if (min == 0 && match_seq(rest, s, send, extglob, depth + 1))
                return 1;
        size_t k = 0;
        while (s + k < send) {
                k += char_bytes(s + k, send);
                if (!alt_matches_prefix(g, open, close, s, s + k, extglob, depth))
                        continue;
                if (match_repeat(g, open, close, rest, s + k, send, extglob, depth + 1, 0))
                        return 1;
        }
        return 0;
}

static int match_group(pat p, size_t gi, const char* nonnull s, const char* nonnull send,
                       int extglob, int depth)
{
        char kind = p.s[gi];
        size_t open = gi + 1;
        size_t close = find_group_close(p, open);
        if (close == SIZE_MAX)
                return 0; /* malformed: treat as no match */
        pat rest = pat_sub(p, close + 1, p.len - close - 1);

        if (kind == '@' || kind == '?') {
                if (kind == '?' && match_seq(rest, s, send, extglob, depth + 1))
                        return 1;
                size_t a = open + 1;
                while (a <= close) {
                        size_t b = next_alt(p, a, close);
                        pat alt = pat_sub(p, a, b - a);
                        pat cat = pat_cat(alt, rest);
                        int r = match_seq(cat, s, send, extglob, depth + 1);
                        pat_free(cat);
                        if (r)
                                return 1;
                        a = b + 1;
                }
                return 0;
        }
        if (kind == '*')
                return match_repeat(p, open, close, rest, s, send, extglob, depth, 0);
        if (kind == '+') {
                size_t k = 0;
                while (s + k < send) {
                        k += char_bytes(s + k, send);
                        if (!alt_matches_prefix(p, open, close, s, s + k, extglob, depth))
                                continue;
                        if (match_repeat(p, open, close, rest, s + k, send, extglob, depth + 1, 0))
                                return 1;
                }
                return 0;
        }
        if (kind == '!') {
                size_t k = 0;
                for (;;) {
                        if (!alt_matches_prefix(p, open, close, s, s + k, extglob, depth) &&
                            match_seq(rest, s + k, send, extglob, depth + 1))
                                return 1;
                        if (s + k >= send)
                                break;
                        k += char_bytes(s + k, send);
                }
                return 0;
        }
        return 0;
}

static int match_seq(pat p, const char* nonnull s, const char* nonnull send, int extglob,
                     int depth)
{
        if (depth > 4096)
                return 0;
        size_t i = 0;
        while (i < p.len) {
                if (p.q[i]) {
                        if (s >= send || *s != p.s[i])
                                return 0;
                        s++;
                        i++;
                        continue;
                }
                char c = p.s[i];
                if (c == '\\' && i + 1 < p.len) {
                        i++;
                        if (s >= send || *s != p.s[i])
                                return 0;
                        s++;
                        i++;
                        continue;
                }
                if (extglob && (c == '?' || c == '*' || c == '+' || c == '@' || c == '!') &&
                    i + 1 < p.len && !p.q[i + 1] && p.s[i + 1] == '(')
                        return match_group(p, i, s, send, extglob, depth);
                if (c == '?') {
                        if (s >= send)
                                return 0;
                        s += char_bytes(s, send);
                        i++;
                        continue;
                }
                if (c == '*') {
                        while (i < p.len && !p.q[i] && p.s[i] == '*')
                                i++;
                        pat rest = pat_sub(p, i, p.len - i);
                        const char* nonnull t = s;
                        for (;;) {
                                if (match_seq(rest, t, send, extglob, depth + 1))
                                        return 1;
                                if (t >= send)
                                        return 0;
                                t += char_bytes(t, send);
                        }
                }
                if (c == '[') {
                        pat pp = pat_sub(p, i, p.len - i);
                        const char* nonnull sp = s;
                        int r = match_bracket(&pp, &sp, send);
                        if (r < 0) {
                                if (s >= send || *s != '[')
                                        return 0;
                                s += char_bytes(s, send);
                                i++;
                                continue;
                        }
                        if (!r)
                                return 0;
                        i = p.len - pp.len;
                        s = sp;
                        continue;
                }
                if (s >= send || *s != c)
                        return 0;
                s++;
                i++;
        }
        return s == send;
}

int sh_match_extglob_n(const char* nonnull pattern, const unsigned char* nonnull qmask,
                       const char* nonnull str, size_t n)
{
        assert(pattern && qmask && str);
        pat p = {pattern, qmask, strlen(pattern)};
        return match_seq(p, str, str + n, 1, 0);
}

int sh_match_n(const char* nonnull pattern, const unsigned char* nonnull qmask,
               const char* nonnull str, size_t n)
{
        assert(pattern && qmask && str);
        pat p = {pattern, qmask, strlen(pattern)};
        return match_seq(p, str, str + n, 0, 0);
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
