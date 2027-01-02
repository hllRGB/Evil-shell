// vim: set sw=8 ts=8 et:
#include "util.h"

#include "common.h"
#include "exec.h"
#include "shell.h"

/* bash prefixes diagnostics with "file: line N: " */
static void error_prefix(int line)
{
        shell* nullable sh = sh_current();
        const char* nullable file = NULL;
        if (sh) {
                file = var_get_str(sh->scope, "BASH_SOURCE");
                if (!file || !*file)
                        file = sh->cf.argv0;
        }
        if (file && *file) {
                if (line > 0)
                        fprintf(stderr, "%s: line %d: ", file, line);
                else
                        fprintf(stderr, "%s: ", file); /* parse-time error */
        } else {
                fputs("evil: ", stderr);
        }
}

static void warn_common(int line, const char* nonnull fmt, va_list ap)
{
        va_list ap2;
        va_copy(ap2, ap);
        int n = vsnprintf(NULL, 0, fmt, ap);
        char* nullable buf = n >= 0 ? xmalloc((size_t)n + 1) : NULL;
        if (buf)
                vsnprintf(buf, (size_t)n + 1, fmt, ap2);
        va_end(ap2);
        if (line <= 0) {
                shell* nullable sh = sh_current();
                line = sh ? sh->ps.current_line : 0;
        }
        fflush(stdout);
        error_prefix(line);
        if (buf)
                fputs(buf, stderr);
        fputc('\n', stderr);
        free(buf);
}

static void sb_grow(strbuf* nonnull b, size_t extra)
{
        if (extra > SIZE_MAX - b->len - 1)
                die("string buffer size overflow");
        size_t need = b->len + extra + 1;
        if (need <= b->cap)
                return;
        size_t nc = b->cap ? b->cap : 64;
        while (nc < need) {
                if (nc > SIZE_MAX / 2)
                        die("string buffer size overflow");
                nc *= 2;
        }
        b->s = xrealloc(b->s, nc);
        b->cap = nc;
}

static void sv_reserve(strvec* nonnull sv, size_t extra)
{
        /* keep one trailing NULL slot so the vector doubles as a C array */
        if (extra > SIZE_MAX - sv->len - 1)
                die("string vector size overflow");
        size_t need = sv->len + extra + 1;
        if (need <= sv->cap)
                return;
        size_t maxcap = SIZE_MAX / sizeof(char*);
        if (need > maxcap)
                die("string vector size overflow");
        size_t nc = sv->cap ? sv->cap : 8;
        if (nc > maxcap / 2)
                nc = need;
        else
                nc *= 2;
        while (nc < need) {
                if (nc > maxcap / 2) {
                        nc = need;
                        break;
                }
                nc *= 2;
        }
        if (sv->a) {
                char* nullable* nonnull nv = arena_alloc(sv->a, nc * sizeof(char*));
                if (sv->v && sv->len)
                        memcpy(nv, sv->v, sv->len * sizeof(char*));
                sv->v = nv;
        } else {
                sv->v = xrealloc(sv->v, nc * sizeof(char*));
        }
        sv->cap = nc;
}

nodiscard char* nonnull xstrdup(const char* nonnull s)
{
        char* nullable p = strdup(s);
        if (!p)
                die("out of memory");
        return p;
}

nodiscard char* nonnull xstrndup(const char* nonnull s, size_t n)
{
        char* nullable p = strndup(s, n);
        if (!p)
                die("out of memory");
        return p;
}

void die(const char* nonnull fmt, ...)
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

void sh_error_prefix(void)
{
        shell* nullable sh = sh_current();
        error_prefix(sh ? sh->ps.current_line : 0);
}

void warnx_(const char* nonnull fmt, ...)
{
        va_list ap;
        va_start(ap, fmt);
        warn_common(0, fmt, ap);
        va_end(ap);
}

/* like warnx_ but with an explicit line instead of the current one */
void warnx_at_(int line, const char* nonnull fmt, ...)
{
        va_list ap;
        va_start(ap, fmt);
        warn_common(line, fmt, ap);
        va_end(ap);
}

/* ---- arena (memm-backed) ---- */

void arena_init(arena* nonnull a)
{
        stinit(a);
}

nodiscard void* nonnull arena_alloc(arena* nonnull a, size_t n)
{
        return stalignalloc(a, n, (uint8_t)_Alignof(max_align_t));
}

nodiscard char* nonnull arena_strdup(arena* nonnull a, const char* nonnull s)
{
        return arena_strndup(a, s, strlen(s));
}

nodiscard char* nonnull arena_strndup(arena* nonnull a, const char* nonnull s, size_t n)
{
        char* nonnull p = stalloc(a, n + 1);
        memcpy(p, s, n);
        p[n] = '\0';
        return p;
}

void arena_reset(arena* nonnull a)
{
        stflush(a);
}

void arena_destroy(arena* nonnull a)
{
        stclear(a);
}

nodiscard arena_checkpoint arena_save(arena* nonnull a)
{
        return stcheckpoint(a);
}

void arena_restore(arena* nonnull a, arena_checkpoint cp)
{
        strewind(a, cp);
}

/* ---- string buffer ---- */

void sb_init(strbuf* nonnull b)
{
        b->s = NULL;
        b->len = 0;
        b->cap = 0;
}

void sb_putc(strbuf* nonnull b, int c)
{
        sb_grow(b, 1);
        b->s[b->len++] = (char)c;
        b->s[b->len] = '\0';
}

void sb_putn(strbuf* nonnull b, const char* nonnull s, size_t n)
{
        sb_grow(b, n);
        memcpy(b->s + b->len, s, n);
        b->len += n;
        b->s[b->len] = '\0';
}

void sb_puts(strbuf* nonnull b, const char* nonnull s)
{
        sb_putn(b, s, strlen(s));
}

void sb_printf(strbuf* nonnull b, const char* nonnull fmt, ...)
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

nodiscard char* nonnull sb_finish(strbuf* nonnull b)
{
        if (!b->s)
                return xstrdup("");
        char* nonnull s = b->s;
        b->s = NULL;
        b->len = b->cap = 0;
        return s;
}

void sb_free(strbuf* nonnull b)
{
        free(b->s);
        sb_init(b);
}

int sh_parse_int(const char* nonnull s, int base, intmax_t min, intmax_t max,
                 intmax_t* nonnull out)
{
        if (!s || !*s)
                return 0;
        char* nullable end = NULL;
        errno = 0;
        intmax_t v = strtoimax(s, &end, base);
        if (errno == ERANGE || end == s || (end && *end) || v < min || v > max)
                return 0;
        *out = v;
        return 1;
}

int sh_parse_uint(const char* nonnull s, int base, uintmax_t max,
                  uintmax_t* nonnull out)
{
        if (!s || !*s)
                return 0;
        const char* nonnull p = s;
        while (*p && isspace((unsigned char)*p))
                p++;
        if (*p == '-')
                return 0;
        char* nullable end = NULL;
        errno = 0;
        uintmax_t v = strtoumax(s, &end, base);
        if (errno == ERANGE || end == s || (end && *end) || v > max)
                return 0;
        *out = v;
        return 1;
}

/* Numeric comparison shared by test(1) / [ ] and [[ ]].
 *
 * bash has two front ends (`test' uses test.c:binary_test with strtoimax
 * operands; `[[ ]]' uses the arithmetic evaluator) but the six integer
 * operators have the same meaning in both (POSIX test: -eq -ne -lt -le -gt
 * -ge).  Callers validate OP first; the final return covers -ge as before.
 *
 * Resources: pure; no allocation. */
int sh_int_compare(intmax_t x, intmax_t y, const char* nonnull op)
{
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

/* Operand handling for test -t / [[ -t ]]: a decimal file descriptor that
 * must fit int (bash test.c: tty_test / cond.c: -t).  Returns 1 for a tty,
 * 0 when not a tty or the value is outside int (bash treats that as false,
 * not an error), and sets *BAD=1 for a non-integer operand so the caller
 * can print "integer expected" with its own builtin prefix.
 *
 * Resources: pure reader; no allocation. */
int sh_tty_fd_test(const char* nonnull arg, int* nonnull bad)
{
        intmax_t fd = 0;
        *bad = 0;
        if (!sh_parse_int(arg, 10, INTMAX_MIN, INTMAX_MAX, &fd)) {
                *bad = 1;
                return 0;
        }
        if (fd < INT_MIN || fd > INT_MAX)
                return 0;
        return isatty((int)fd) == 1;
}

void sh_qsort(void* nullable base, size_t n, size_t sz,
              int (*nonnull cmp)(const void*, const void*))
{
        if (base && n > 1)
                qsort(base, n, sz, cmp);
}

char* nonnull sh_quote_single(const char* nonnull s)
{
        strbuf b;
        sb_init(&b);
        sb_putc(&b, '\'');
        for (const char* nonnull p = s; *p; p++) {
                if (*p == '\'')
                        sb_puts(&b, "'\\''");
                else
                        sb_putc(&b, *p);
        }
        sb_putc(&b, '\'');
        return sb_finish(&b);
}

unsigned char* nonnull sh_lower_qmask(const char* nonnull pat, const unsigned char* nullable q,
                                      const char* nonnull low)
{
        size_t n = strlen(low);
        unsigned char* nonnull nq = xcalloc(n + 1, 1);
        size_t si = 0, di = 0;
        while (pat[si] && di < n) {
                size_t sl = mb_char_bytes(pat + si);
                if (sl > strlen(pat + si))
                        sl = strlen(pat + si);
                size_t dl = mb_char_bytes(low + di);
                if (di + dl > n)
                        dl = n - di;
                if (q && q[si] && dl)
                        memset(nq + di, q[si], dl);
                si += sl;
                di += dl;
        }
        return nq;
}

/* ---- string vector ---- */

void sv_init(strvec* nonnull sv)
{
        sv->v = NULL;
        sv->len = 0;
        sv->cap = 0;
        sv->a = NULL;
        sv->elems_in_arena = 0;
}

void sv_push(strvec* nonnull sv, char* nonnull s)
{
        if (sv->len + 1 >= sv->cap)
                sv_reserve(sv, 1);
        sv->v[sv->len++] = s;
        sv->v[sv->len] = NULL;
}

void sv_free(strvec* nonnull sv)
{
        if (!sv->elems_in_arena)
                for (size_t i = 0; i < sv->len; i++)
                        free(sv->v[i]);
        if (!sv->a)
                free(sv->v);
        sv_init(sv);
}

/* ---- multibyte ---- */

nodiscard size_t mb_char_bytes(const char* nonnull s)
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

nodiscard size_t mb_str_len(const char* nonnull s)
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

nodiscard size_t mb_byte_off(const char* nonnull s, size_t char_idx)
{
        size_t off = 0;
        while (char_idx-- && s[off])
                off += mb_char_bytes(s + off);
        return off;
}

/* Read all bytes from FD into a new heap string, retrying EINTR.
 *
 * bash command substitution (subst.c: command_substitute) and $(<file)
 * read a pipe/file to EOF and strip every trailing newline from the result;
 * STRIP_NL selects that rule.  The descriptor is drained but not closed --
 * the caller owns it and decides when to close/wait.
 *
 * Resources: returns an xmalloc'd NUL-terminated string (empty on immediate
 * EOF); read errors other than EINTR end the stream like EOF, matching the
 * callers' previous loops. */
char* nonnull read_fd_strip_newlines(int fd, int strip_nl)
{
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
        char* nonnull r = sb_finish(&b);
        if (strip_nl) {
                size_t len = strlen(r);
                while (len && r[len - 1] == '\n')
                        r[--len] = 0;
        }
        return r;
}

/* ---- escape decoding ---- */

/* Read at most MAX hexadecimal digits from *PP, advancing *PP past them,
 * and store the value in *OUT.  Returns the digit count (0 = none).
 *
 * bash's three backslash decoders (echo -e, printf's format/%b, and $'...')
 * all use the same rule for hex escapes: \x takes at most 2 digits, \u at
 * most 4 and \U at most 8 (bash lib/sh/strtrans.c: ansicstr / echo.c:
 * print_escape_char); what differs is only what each context does with the
 * value (UTF-8 encoding, locale fallback, warnings).  Keeping the digit
 * reader in one place stops those limits from drifting apart again.
 *
 * Resources: pure reader; *PP points into caller-owned text, no allocation. */
int hex_escape_parse(const char* nonnull* nonnull pp, int max, unsigned long* nonnull out)
{
        const char* nonnull p = *pp;
        unsigned long v = 0;
        int k = 0;
        while (k < max && isxdigit((unsigned char)*p)) {
                v = v * 16 + (isdigit((unsigned char)*p)
                                  ? (unsigned long)(*p - '0')
                                  : (unsigned long)(tolower((unsigned char)*p) - 'a' + 10));
                p++;
                k++;
        }
        *pp = p;
        *out = v;
        return k;
}

/* ---- declaration quoting (stdout) ---- */

/* Append S in bash's $'...' escape form to B.
 *
 * bash uses one escape table for $'...' quoting in printf %q (printf.def:
 * sh_quote_reusable) and in declare -p / ${x@A} (subst.c: ansic_quote):
 * \n\t\r\a\b\f\v and `\`/`'' are escaped, other control bytes print as
 * \NNN octal and non-ASCII bytes pass through.  The only difference is
 * ESC (0x1b): printf %q spells it \E, the declaration contexts leave it to
 * the octal default \033.  ESC_AS_E selects the printf spelling.
 *
 * Resources: appends to caller-owned B (strbuf grows as needed); pure
 * reader of S. */
void sb_puts_ansi_c(strbuf* nonnull b, const char* nonnull s, int esc_as_e)
{
        sb_puts(b, "$'");
        for (const unsigned char* nonnull p = (const unsigned char*)s; *p; p++) {
                switch (*p) {
                case '\n':
                        sb_puts(b, "\\n");
                        break;
                case '\t':
                        sb_puts(b, "\\t");
                        break;
                case '\r':
                        sb_puts(b, "\\r");
                        break;
                case '\a':
                        sb_puts(b, "\\a");
                        break;
                case '\b':
                        sb_puts(b, "\\b");
                        break;
                case '\f':
                        sb_puts(b, "\\f");
                        break;
                case '\v':
                        sb_puts(b, "\\v");
                        break;
                case '\\':
                        sb_puts(b, "\\\\");
                        break;
                case '\'':
                        sb_puts(b, "\\'");
                        break;
                case 27:
                        if (esc_as_e)
                                sb_puts(b, "\\E");
                        else
                                sb_printf(b, "\\%03o", *p);
                        break;
                default:
                        if (*p < 0x20 || *p == 0x7f)
                                sb_printf(b, "\\%03o", *p);
                        else
                                sb_putc(b, *p);
                }
        }
        sb_putc(b, '\'');
}

/* Write S in bash's $'...' escape form, used by declare -p and set when a
 * value contains control characters (bash print_assignment/sh_quote_...):
 * \n\t\r\a\b\f\v and `\`/`'' escaped, other control bytes as \NNN octal;
 * non-ASCII bytes pass through unchanged (bash keeps multibyte bytes
 * literal in $'...').  ESC is written as the octal \033, not \E, in the
 * declaration contexts (printf %q uses \E separately).
 *
 * Resources: writes to stdout only, no allocation. */
void sh_print_ctrl_quoted(const char* nonnull s)
{
        fputs("$'", stdout);
        for (const unsigned char* nonnull p = (const unsigned char*)s; *p; p++) {
                switch (*p) {
                case '\n':
                        fputs("\\n", stdout);
                        break;
                case '\t':
                        fputs("\\t", stdout);
                        break;
                case '\r':
                        fputs("\\r", stdout);
                        break;
                case '\a':
                        fputs("\\a", stdout);
                        break;
                case '\b':
                        fputs("\\b", stdout);
                        break;
                case '\f':
                        fputs("\\f", stdout);
                        break;
                case '\v':
                        fputs("\\v", stdout);
                        break;
                case '\\':
                        fputs("\\\\", stdout);
                        break;
                case '\'':
                        fputs("\\'", stdout);
                        break;
                default:
                        if (*p < 0x20 || *p == 0x7f)
                                printf("\\%03o", *p);
                        else
                                putchar(*p);
                }
        }
        putchar('\'');
}

/* Print S in the single-quote-only-when-needed form bash uses in `set' and
 * in plain `declare'/`typeset' listings (bash sh_single_quote, flags=0):
 * control characters switch to $'...' (sh_print_ctrl_quoted); otherwise a
 * value consisting only of [A-Za-z0-9_./:@%+=,-] prints bare, and anything
 * else is wrapped in single quotes with embedded `' spelled `'\''.  An empty
 * value prints nothing after `name=' (bash does not print `''' there).
 *
 * Resources: writes to stdout only; no allocation. */
void sh_print_sq_quoted(const char* nonnull s)
{
        int ctrl = 0;
        for (const char* nonnull p = s; *p; p++)
                if ((unsigned char)*p < 0x20 || *p == 0x7f) {
                        ctrl = 1;
                        break;
                }
        if (ctrl) {
                sh_print_ctrl_quoted(s);
                return;
        }
        int need = 0;
        for (const char* nonnull p = s; *p; p++)
                if (!(isalnum((unsigned char)*p) || strchr("_./:@%+=,-", *p))) {
                        need = 1;
                        break;
                }
        if (!need) {
                fputs(s, stdout);
                return;
        }
        putchar('\'');
        for (const char* nonnull p = s; *p; p++) {
                if (*p == '\'')
                        fputs("'\\''", stdout);
                else
                        putchar(*p);
        }
        putchar('\'');
}

/* Write S double-quoted for declaration output: control characters switch
 * to $'...' (sh_print_ctrl_quoted), otherwise `"` \ $ ` are escaped and the
 * text stays inside `"..."'.  This is the shell-quotable form bash uses in
 * `declare -p' values and in `set' array elements.
 *
 * Resources: writes to stdout only, no allocation. */
void sh_print_dq_quoted(const char* nonnull s)
{
        int ctrl = 0;
        for (const char* nonnull p = s; *p; p++)
                if ((unsigned char)*p < 0x20 || *p == 0x7f) {
                        ctrl = 1;
                        break;
                }
        if (ctrl) {
                sh_print_ctrl_quoted(s);
                return;
        }
        putchar('"');
        for (; *s; s++) {
                if (*s == '"' || *s == '\\' || *s == '$' || *s == '`')
                        putchar('\\');
                putchar(*s);
        }
        putchar('"');
}

nodiscard char* nonnull decode_escapes(const char* nonnull s)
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
                        unsigned long v = 0;
                        if (hex_escape_parse(&s, 2, &v) == 0) {
                                /* no hex digits: the escape is literal (bash) */
                                sb_putc(&b, '\\');
                                sb_putc(&b, 'x');
                        } else {
                                sb_putc(&b, (int)v);
                        }
                        break;
                }
                case 'u':
                case 'U': {
                        int max = c == 'u' ? 4 : 8;
                        unsigned long v = 0;
                        if (hex_escape_parse(&s, max, &v) == 0) {
                                /* no hex digits: the escape is literal (bash) */
                                sb_putc(&b, '\\');
                                sb_putc(&b, c);
                                break;
                        }
                        /* out-of-range code points become U+FFFD (bash) */
                        if (v > 0x10FFFF)
                                v = 0xFFFD;
                        /* utf-8 encode (single-byte locales keep \uXXXX) */
                        if (v < 0x80) {
                                sb_putc(&b, (int)v);
                        } else if (MB_CUR_MAX <= 1) {
                                sb_putc(&b, '\\');
                                sb_putc(&b, c);
                                /* wide enough for any unsigned long */
                                // char hb[2 * sizeof(unsigned long) + 1]; // wha 
                                char hb[17]; // gcc says 17 here
                                snprintf(hb, sizeof(hb), "%0*lX", max, (unsigned long)v);
                                sb_puts(&b, hb);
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

nodiscard char* nonnull ansi_c_decode(const char* nonnull p, const char* nonnull end, const char* nonnull* nonnull out_end)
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
                                const char* nonnull q = p + 3;
                                unsigned long v = 0;
                                int any = 0;
                                while (q < end && isxdigit((unsigned char)*q)) {
                                        v = v * 16 + (isdigit((unsigned char)*q)
                                                          ? (unsigned long)(*q - '0')
                                                          : (unsigned long)(tolower((unsigned char)*q) - 'a' + 10));
                                        q++;
                                        any = 1;
                                }
                                if (any) {
                                        /* bash needs no closing brace: it
                                         * consumes the hex run and keeps the
                                         * low byte; a '}' is eaten if present */
                                        if (q < end && *q == '}')
                                                q++;
                                        sb_putc(&b, (int)(v & 0xFF));
                                        p = q;
                                        continue;
                                }
                                if (q < end && *q == '}') {
                                        /* \x{} produces nothing (bash) */
                                        p = q + 1;
                                        continue;
                                }
                        }
                        char tmp[16] = {'\\', p[1], 0, 0, 0, 0, 0, 0};
                        p += 2;
                        /* let decode_escapes handle it, including octal/x/u digits */
                        const char* nonnull q = p;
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
                        char* nonnull dec = decode_escapes(tmp);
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

nodiscard char* nonnull str_tolower_dup(const char* nonnull s)
{
        strbuf b;
        sb_init(&b);
        const char* nonnull p = s;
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

nodiscard int str_ptr_cmp(const void* nonnull a, const void* nonnull b)
{
        return strcmp(*(char* const*)a, *(char* const*)b);
}

nodiscard char* nullable path_search_next(const char* nonnull path, const char* nullable* nonnull cursor, const char* nonnull name)
{
        const char* nullable p = *cursor;
        if (!p)
                return NULL;
        const char* nullable end = strchr(p, ':');
        size_t dlen = end ? (size_t)(end - p) : strlen(p);
        *cursor = end ? end + 1 : NULL;
        strbuf b;
        sb_init(&b);
        if (dlen == 0)
                sb_putc(&b, '.');
        else
                sb_putn(&b, p, dlen);
        sb_putc(&b, '/');
        sb_puts(&b, name);
        return sb_finish(&b);
}
