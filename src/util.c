// vim: set sw=8 ts=8 et:
#include "util.h"

#include "exec.h"
#include "shell.h"

#include <wchar.h>
#include <wctype.h>

char* xstrdup(const char* s)
{
        char* p = strdup(s);
        if (!p)
                die("out of memory");
        return p;
}

char* xstrndup(const char* s, size_t n)
{
        char* p = strndup(s, n);
        if (!p)
                die("out of memory");
        return p;
}

void die(const char* fmt, ...)
{
        va_list ap;
        fflush(stdout);
        fputs("evil: ", stderr);
        va_start(ap, fmt);
        vfprintf(stderr, fmt, ap);
        va_end(ap);
        fputc('\n', stderr);
        exit(2);
}

/* bash prefixes diagnostics with "file: line N: " */
void sh_error_prefix(void)
{
        shell* sh = sh_current();
        const char* file = NULL;
        if (sh) {
                file = var_get_str(sh->scope, "BASH_SOURCE");
                if (!file || !*file)
                        file = sh->argv0;
        }
        if (file && *file) {
                if (sh->current_line > 0)
                        fprintf(stderr, "%s: line %d: ", file, sh->current_line);
                else
                        fprintf(stderr, "%s: ", file); /* parse-time error */
        } else {
                fputs("evil: ", stderr);
        }
}

void warnx_(const char* fmt, ...)
{
        va_list ap;
        char buf[4096];
        va_start(ap, fmt);
        vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        fflush(stdout);
        sh_error_prefix();
        fputs(buf, stderr);
        fputc('\n', stderr);
}

/* ---- arena (memm-backed) ---- */

void arena_init(arena* a)
{
        stinit(a);
}

void* arena_alloc(arena* a, size_t n)
{
        return stalignalloc(a, n, (uint8_t)_Alignof(max_align_t));
}

char* arena_strdup(arena* a, const char* s)
{
        return arena_strndup(a, s, strlen(s));
}

char* arena_strndup(arena* a, const char* s, size_t n)
{
        char* p = stalloc(a, n + 1);
        memcpy(p, s, n);
        p[n] = '\0';
        return p;
}

void arena_reset(arena* a)
{
        stflush(a);
}

void arena_destroy(arena* a)
{
        stclear(a);
}

arena_checkpoint arena_save(arena* a)
{
        return stcheckpoint(a);
}

void arena_restore(arena* a, arena_checkpoint cp)
{
        strewind(a, cp);
}

/* ---- string buffer ---- */

void sb_init(strbuf* b)
{
        b->s = NULL;
        b->len = 0;
        b->cap = 0;
}

static void sb_grow(strbuf* b, size_t extra)
{
        if (b->len + extra + 1 <= b->cap)
                return;
        size_t nc = b->cap ? b->cap : 64;
        while (nc < b->len + extra + 1)
                nc *= 2;
        b->s = xrealloc(b->s, nc);
        b->cap = nc;
}

void sb_putc(strbuf* b, int c)
{
        sb_grow(b, 1);
        b->s[b->len++] = (char)c;
        b->s[b->len] = '\0';
}

void sb_putn(strbuf* b, const char* s, size_t n)
{
        sb_grow(b, n);
        memcpy(b->s + b->len, s, n);
        b->len += n;
        b->s[b->len] = '\0';
}

void sb_puts(strbuf* b, const char* s)
{
        sb_putn(b, s, strlen(s));
}

void sb_printf(strbuf* b, const char* fmt, ...)
{
        va_list ap;
        va_start(ap, fmt);
        va_list ap2;
        va_copy(ap2, ap);
        int n = vsnprintf(NULL, 0, fmt, ap);
        va_end(ap);
        if (n < 0) {
                va_end(ap2);
                return;
        }
        sb_grow(b, (size_t)n);
        vsnprintf(b->s + b->len, (size_t)n + 1, fmt, ap2);
        va_end(ap2);
        b->len += (size_t)n;
}

char* sb_finish(strbuf* b)
{
        if (!b->s)
                return xstrdup("");
        char* s = b->s;
        b->s = NULL;
        b->len = b->cap = 0;
        return s;
}

void sb_free(strbuf* b)
{
        free(b->s);
        sb_init(b);
}

/* ---- string vector ---- */

void sv_init(strvec* sv)
{
        sv->v = NULL;
        sv->len = 0;
        sv->cap = 0;
}

void sv_push(strvec* sv, char* s)
{
        /* keep one trailing NULL slot so the vector doubles as a C array */
        if (sv->len + 1 >= sv->cap) {
                sv->cap = sv->cap ? sv->cap * 2 : 8;
                sv->v = xrealloc(sv->v, sv->cap * sizeof(char*));
        }
        sv->v[sv->len++] = s;
        sv->v[sv->len] = NULL;
}

void sv_push_owned(strvec* sv, char* s)
{
        sv_push(sv, s);
}

void sv_free(strvec* sv)
{
        for (size_t i = 0; i < sv->len; i++)
                free(sv->v[i]);
        free(sv->v);
        sv_init(sv);
}

/* ---- quote-aware scanning ---- */

static const char* to_end(const char* p, const char* end)
{
        return end ? end : p + strlen(p);
}

const char* scan_skip_sq(const char* p, const char* end)
{
        end = to_end(p, end);
        p++; /* opening ' */
        while (p < end && *p != '\'')
                p++;
        return p < end ? p + 1 : end;
}

static const char* ansi_c_end(const char* p, const char* end)
{
        p++;
        while (p < end) {
                if (*p == '\\') {
                        p += (p + 1 < end) ? 2 : 1;
                        continue;
                }
                if (*p == '\'')
                        return p + 1;
                p++;
        }
        return end;
}

const char* scan_skip_bt(const char* p, const char* end)
{
        end = to_end(p, end);
        p++;
        while (p < end) {
                if (*p == '\\')
                        p += (p + 1 < end) ? 2 : 1;
                else if (*p == '`')
                        return p + 1;
                else
                        p++;
        }
        return end;
}

const char* scan_skip_group(const char* p, const char* end, int open, int close);

const char* scan_skip_dq(const char* p, const char* end)
{
        end = to_end(p, end);
        p++;
        while (p < end) {
                char c = *p;
                if (c == '\\')
                        p += (p + 1 < end) ? 2 : 1;
                else if (c == '"')
                        return p + 1;
                else if (c == '`')
                        p = scan_skip_bt(p, end);
                else if (c == '$' && p + 1 < end && p[1] == '(')
                        p = scan_skip_group(p + 2, end, '(', ')');
                else if (c == '$' && p + 1 < end && p[1] == '{')
                        p = scan_skip_group(p + 2, end, '{', '}');
                else
                        p++;
        }
        return end;
}

const char* scan_skip_dollar(const char* p, const char* end)
{
        if (p + 1 >= end)
                return p + 1;
        char n = p[1];
        if (n == '(')
                return scan_skip_group(p + 2, end, '(', ')');
        if (n == '{')
                return scan_skip_group(p + 2, end, '{', '}');
        if (n == '\'')
                return ansi_c_end(p + 1, end);
        if (n == '"')
                return scan_skip_dq(p + 1, end);
        return p + 1;
}

const char* scan_skip_group(const char* p, const char* end, int open, int close)
{
        return scan_skip_group_ex(p, end, open, close, open == '(');
}

const char* scan_skip_group_ex(const char* p, const char* end, int open, int close,
                               int comments)
{
        end = to_end(p, end);
        const char* begin = p;
        int depth = 1;
        while (p < end) {
                char c = *p;
                if (c == '\\') {
                        p += (p + 1 < end) ? 2 : 1;
                        continue;
                }
                if (comments && c == '#' &&
                    (p == begin || strchr(" \t\n;&|()", p[-1]))) {
                        /* comment inside a command substitution / process substitution */
                        while (p < end && *p != '\n')
                                p++;
                        continue;
                }
                if (c == '\'') {
                        p = scan_skip_sq(p, end);
                        continue;
                }
                if (c == '"') {
                        p = scan_skip_dq(p, end);
                        continue;
                }
                if (c == '`') {
                        p = scan_skip_bt(p, end);
                        continue;
                }
                if (c == '$' && p + 1 < end && (p[1] == '(' || p[1] == '{')) {
                        p = scan_skip_dollar(p, end);
                        continue;
                }
                if (c == open)
                        depth++;
                else if (c == close) {
                        depth--;
                        if (depth == 0)
                                return p + 1;
                }
                p++;
        }
        return end;
}

const char* scan_dparen_end(const char* p, const char* end)
{
        int depth = 0;
        while (p < end) {
                char c = *p;
                if (c == '\\' && p + 1 < end) {
                        p += 2;
                        continue;
                }
                if (c == '\'' || c == '"') {
                        p = (c == '\'') ? scan_skip_sq(p, end) : scan_skip_dq(p, end);
                        continue;
                }
                if (c == '[') {
                        /* array subscript: brackets balanced */
                        int bd = 0;
                        while (p < end) {
                                if (*p == '[')
                                        bd++;
                                else if (*p == ']') {
                                        bd--;
                                        if (bd == 0) {
                                                p++;
                                                break;
                                        }
                                }
                                p++;
                        }
                        continue;
                }
                if (c == '(') {
                        depth++;
                        p++;
                        continue;
                }
                if (c == ')') {
                        if (depth == 0) {
                                if (p + 1 < end && p[1] == ')')
                                        return p;
                                p++;
                                continue;
                        }
                        depth--;
                        p++;
                        continue;
                }
                p++;
        }
        return NULL;
}

/* ---- multibyte ---- */

size_t mb_char_bytes(const char* s)
{
        if (!*s || !MB_CUR_MAX)
                return *s ? 1 : 0;
        if ((unsigned char)*s < 0x80)
                return 1; /* ASCII fast path */
        mbstate_t st;
        memset(&st, 0, sizeof(st));
        size_t r = mbrlen(s, MB_CUR_MAX, &st);
        if (r == (size_t)-1 || r == (size_t)-2 || r == 0)
                return 1; /* invalid or incomplete: treat as one byte */
        return r;
}

size_t mb_str_len(const char* s)
{
        size_t n = 0;
        if (!s)
                return 0;
        while (*s) {
                s += mb_char_bytes(s);
                n++;
        }
        return n;
}

size_t mb_byte_off(const char* s, size_t char_idx)
{
        size_t off = 0;
        while (char_idx-- && s[off])
                off += mb_char_bytes(s + off);
        return off;
}

/* ---- escape decoding ---- */

char* decode_escapes(const char* s)
{
        strbuf b;
        sb_init(&b);
        while (*s) {
                if (*s != '\\') {
                        sb_putc(&b, *s++);
                        continue;
                }
                s++;
                char c = *s;
                if (!c) {
                        sb_putc(&b, '\\');
                        break;
                }
                s++;
                switch (c) {
                case 'n':
                        sb_putc(&b, '\n');
                        break;
                case 't':
                        sb_putc(&b, '\t');
                        break;
                case 'r':
                        sb_putc(&b, '\r');
                        break;
                case 'a':
                        sb_putc(&b, '\a');
                        break;
                case 'b':
                        sb_putc(&b, '\b');
                        break;
                case 'e':
                case 'E':
                        sb_putc(&b, 27);
                        break;
                case 'f':
                        sb_putc(&b, '\f');
                        break;
                case 'v':
                        sb_putc(&b, '\v');
                        break;
                case '\\':
                        sb_putc(&b, '\\');
                        break;
                case '\'':
                        sb_putc(&b, '\'');
                        break;
                case '"':
                        sb_putc(&b, '"');
                        break;
                case '?':
                        sb_putc(&b, '?');
                        break;
                case 'x': {
                        int v = 0, k = 0;
                        while (k < 2 && isxdigit((unsigned char)*s)) {
                                v = v * 16 + (isdigit((unsigned char)*s) ? *s - '0' : tolower(*s) - 'a' + 10);
                                s++;
                                k++;
                        }
                        sb_putc(&b, v);
                        break;
                }
                case 'u':
                case 'U': {
                        int max = c == 'u' ? 4 : 8;
                        long v = 0;
                        int k = 0;
                        while (k < max && isxdigit((unsigned char)*s)) {
                                v = v * 16 + (isdigit((unsigned char)*s) ? *s - '0' : tolower(*s) - 'a' + 10);
                                s++;
                                k++;
                        }
                        /* utf-8 encode */
                        if (v < 0x80) {
                                sb_putc(&b, (int)v);
                        } else if (v < 0x800) {
                                sb_putc(&b, 0xC0 | (int)(v >> 6));
                                sb_putc(&b, 0x80 | (int)(v & 0x3F));
                        } else if (v < 0x10000) {
                                sb_putc(&b, 0xE0 | (int)(v >> 12));
                                sb_putc(&b, 0x80 | (int)((v >> 6) & 0x3F));
                                sb_putc(&b, 0x80 | (int)(v & 0x3F));
                        } else {
                                sb_putc(&b, 0xF0 | (int)(v >> 18));
                                sb_putc(&b, 0x80 | (int)((v >> 12) & 0x3F));
                                sb_putc(&b, 0x80 | (int)((v >> 6) & 0x3F));
                                sb_putc(&b, 0x80 | (int)(v & 0x3F));
                        }
                        break;
                }
                default:
                        if (c >= '0' && c <= '7') {
                                int v = c - '0';
                                int k = 1;
                                while (k < 3 && *s >= '0' && *s <= '7') {
                                        v = v * 8 + (*s - '0');
                                        s++;
                                        k++;
                                }
                                sb_putc(&b, v);
                        } else {
                                sb_putc(&b, '\\');
                                sb_putc(&b, c);
                        }
                }
        }
        return sb_finish(&b);
}

char* ansi_c_decode(const char* p, const char* end, const char** out_end)
{
        strbuf b;
        sb_init(&b);
        while (p < end) {
                if (*p == '\\' && p + 1 < end) {
                        if (p[1] == 'c' && p + 2 < end) {
                                /* \cX: control character, \c? is DEL (bash) */
                                unsigned char x = (unsigned char)p[2];
                                sb_putc(&b, x == '?' ? 0x7f : (x & 0x1f));
                                p += 3;
                                continue;
                        }
                        if (p[1] == 'x' && p + 2 < end && p[2] == '{') {
                                /* \x{HEX...}: any number of hex digits (bash) */
                                const char* q = p + 3;
                                unsigned long v = 0;
                                int any = 0;
                                while (q < end && isxdigit((unsigned char)*q)) {
                                        v = v * 16 + (isdigit((unsigned char)*q)
                                                          ? (unsigned long)(*q - '0')
                                                          : (unsigned long)(tolower((unsigned char)*q) - 'a' + 10));
                                        q++;
                                        any = 1;
                                }
                                if (any && q < end && *q == '}') {
                                        /* bash keeps only the low byte */
                                        sb_putc(&b, (int)(v & 0xFF));
                                        p = q + 1;
                                        continue;
                                }
                        }
                        char tmp[16] = {'\\', p[1], 0, 0, 0, 0, 0, 0};
                        p += 2;
                        /* let decode_escapes handle it, including octal/x/u digits */
                        const char* q = p;
                        if (tmp[1] == 'x') {
                                int k = 0;
                                while (k < 2 && q < end && isxdigit((unsigned char)*q)) {
                                        tmp[2 + k] = *q;
                                        q++;
                                        k++;
                                }
                        } else if (tmp[1] == 'u' || tmp[1] == 'U') {
                                int max = tmp[1] == 'u' ? 4 : 8;
                                int k = 0;
                                while (k < max && q < end && isxdigit((unsigned char)*q)) {
                                        tmp[2 + k] = *q;
                                        q++;
                                        k++;
                                }
                        } else if (tmp[1] >= '0' && tmp[1] <= '7') {
                                int k = 0;
                                while (k < 2 && q < end && *q >= '0' && *q <= '7') {
                                        tmp[2 + k] = *q;
                                        q++;
                                        k++;
                                }
                        }
                        if ((tmp[1] == 'x' || tmp[1] == 'u' || tmp[1] == 'U') && tmp[2] == 0) {
                                /* no hex digits: the escape is literal (bash) */
                                sb_putc(&b, '\\');
                                sb_putc(&b, tmp[1]);
                                p = q;
                                continue;
                        }
                        char* dec = decode_escapes(tmp);
                        sb_puts(&b, dec);
                        free(dec);
                        p = q;
                        continue;
                }
                if (*p == '\'') {
                        p++;
                        break;
                }
                sb_putc(&b, *p++);
        }
        *out_end = p;
        return sb_finish(&b);
}

char* str_tolower_dup(const char* s)
{
        strbuf b;
        sb_init(&b);
        const char* p = s;
        while (*p) {
                mbstate_t st;
                memset(&st, 0, sizeof(st));
                wchar_t wc;
                size_t r = mbrtowc(&wc, p, MB_CUR_MAX, &st);
                if (r == (size_t)-1 || r == (size_t)-2 || r == 0) {
                        sb_putc(&b, (char)tolower((unsigned char)*p));
                        p++;
                        continue;
                }
                wchar_t nwc = towlower(wc);
                char tmp[MB_LEN_MAX * 2];
                mbstate_t ost;
                memset(&ost, 0, sizeof(ost));
                size_t w = wcrtomb(tmp, nwc, &ost);
                if (w == (size_t)-1)
                        sb_putn(&b, p, r);
                else
                        sb_putn(&b, tmp, w);
                p += r;
        }
        return sb_finish(&b);
}
