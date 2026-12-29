// vim: set sw=8 ts=8 et:
#include "builtins.h"

#include "exec.h"
#include "expand.h"
#include "var.h"

static void utf8_put(strbuf* nonnull out, unsigned long v)
{
        if (v < 0x80) {
                sb_putc(out, (int)v);
        } else if (v < 0x800) {
                sb_putc(out, 0xC0 | (int)(v >> 6));
                sb_putc(out, 0x80 | (int)(v & 0x3F));
        } else if (v < 0x10000) {
                sb_putc(out, 0xE0 | (int)(v >> 12));
                sb_putc(out, 0x80 | (int)((v >> 6) & 0x3F));
                sb_putc(out, 0x80 | (int)(v & 0x3F));
        } else {
                sb_putc(out, 0xF0 | (int)(v >> 18));
                sb_putc(out, 0x80 | (int)((v >> 12) & 0x3F));
                sb_putc(out, 0x80 | (int)((v >> 6) & 0x3F));
                sb_putc(out, 0x80 | (int)(v & 0x3F));
        }
}

/* decode one backslash escape at *pp; returns 1 if \c was seen (stop output) */
static int put_escape(const char* nonnull* nonnull pp, strbuf* nonnull out, int in_fmt)
{
        const char* nonnull p = *pp;
        p++; /* backslash */
        char c = *p;
        if (!c) {
                sb_putc(out, '\\');
                *pp = p;
                return 0;
        }
        p++;
        switch (c) {
        case 'a':
                sb_putc(out, '\a');
                break;
        case 'b':
                sb_putc(out, '\b');
                break;
        case 'e':
        case 'E':
                sb_putc(out, 27);
                break;
        case 'f':
                sb_putc(out, '\f');
                break;
        case 'n':
                sb_putc(out, '\n');
                break;
        case 'r':
                sb_putc(out, '\r');
                break;
        case 't':
                sb_putc(out, '\t');
                break;
        case 'v':
                sb_putc(out, '\v');
                break;
        case '\\':
                sb_putc(out, '\\');
                break;
        case '"':
        case '\'':
                /* only the format string removes the backslash */
                if (!in_fmt)
                        sb_putc(out, '\\');
                sb_putc(out, c);
                break;
        case 'c':
                /* only %b stops output at \c; in the format it is literal */
                if (!in_fmt) {
                        *pp = p;
                        return 1;
                }
                sb_putc(out, '\\');
                sb_putc(out, 'c');
                break;
        case 'x': {
                int v = 0, k = 0;
                while (k < 2 && isxdigit((unsigned char)*p)) {
                        v = v * 16 + (isdigit((unsigned char)*p) ? *p - '0' : tolower((unsigned char)*p) - 'a' + 10);
                        p++;
                        k++;
                }
                if (k == 0) {
                        sb_putc(out, '\\');
                        sb_putc(out, 'x');
                        warnx_("printf: missing hex digit for \\x");
                } else {
                        sb_putc(out, v);
                }
                break;
        }
        case 'u':
        case 'U': {
                int max = c == 'u' ? 4 : 8;
                unsigned long v = 0;
                int k = 0;
                while (k < max && isxdigit((unsigned char)*p)) {
                        v = v * 16 + (isdigit((unsigned char)*p) ? *p - '0' : tolower((unsigned char)*p) - 'a' + 10);
                        p++;
                        k++;
                }
                if (k == 0) {
                        sb_putc(out, '\\');
                        sb_putc(out, c);
                        warnx_("printf: missing hex digit for \\%c", c);
                } else if (v < 0x80) {
                        sb_putc(out, (int)v);
                } else if (MB_CUR_MAX <= 1) {
                        /* single-byte locale: keep the escape literally */
                        sb_putc(out, '\\');
                        sb_putc(out, c);
                        /* wide enough for any unsigned long */
                        // char hb[2 * sizeof(unsigned long) + 1]; // wha
                        char hb[17]; // gcc says 17 here
                        snprintf(hb, sizeof(hb), "%0*lX", max, v);
                        sb_puts(out, hb);
                } else {
                        utf8_put(out, v);
                }
                break;
        }
        default:
                if (c >= '0' && c <= '7') {
                        int v = c - '0';
                        int k = 1;
                        if (c == '0') {
                                /* \0nnn: up to three digits after the 0 */
                                v = 0;
                                k = 0;
                        }
                        while (k < 3 && *p >= '0' && *p <= '7') {
                                v = v * 8 + (*p - '0');
                                p++;
                                k++;
                        }
                        sb_putc(out, v);
                } else {
                        sb_putc(out, '\\');
                        sb_putc(out, c);
                }
        }
        *pp = p;
        return 0;
}

static char* nonnull q_quote(const char* nonnull s)
{
        if (!*s)
                return xstrdup("''");
        int has_ctrl = 0;
        for (const char* nonnull p = s; *p; p++)
                if ((unsigned char)*p < 0x20 || *p == 0x7f) {
                        has_ctrl = 1;
                        break;
                }
        if (has_ctrl) {
                strbuf b;
                sb_init(&b);
                sb_puts(&b, "$'");
                for (const char* nonnull p = s; *p; p++) {
                        char c = *p;
                        switch (c) {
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
                        case 27:
                                sb_puts(&b, "\\E");
                                break;
                        default:
                                if ((unsigned char)c < 0x20 || c == 0x7f)
                                        sb_printf(&b, "\\%03o", (unsigned char)c);
                                else
                                        sb_putc(&b, c);
                                break;
                        }
                }
                sb_putc(&b, '\'');
                return sb_finish(&b);
        }
        strbuf b;
        sb_init(&b);
        for (const char* nonnull p = s; *p; p++) {
                int q = !(isalnum((unsigned char)*p) || strchr("_@%+=:,./-", *p));
                if (*p == '#')
                        q = p == s; /* only at the start */
                else if (*p == '~')
                        q = p == s || p[-1] == ':' || p[-1] == '=';
                if (q)
                        sb_putc(&b, '\\');
                sb_putc(&b, *p);
        }
        return sb_finish(&b);
}

/* %Q: quote for reuse as shell input (backslash style, bash) */
static void q_backslash(strbuf* nonnull out, const char* nonnull s)
{
        if (!*s) {
                sb_puts(out, "''");
                return;
        }
        for (const char* nonnull p = s; *p; p++) {
                if ((unsigned char)*p < 0x20 || *p == 0x7f) {
                        char* nonnull qq = q_quote(s);
                        sb_puts(out, qq);
                        free(qq);
                        return;
                }
        }
        for (const char* nonnull p = s; *p; p++) {
                char c = *p;
                int q = strchr(" \t\n\\'\"`$&;|<>(){}[]*?!#^,", c) != NULL;
                if (c == '#' && p != s)
                        q = 0;
                if (c == '~' && (p == s || p[-1] == ':' || p[-1] == '='))
                        q = 1;
                if (q)
                        sb_putc(out, '\\');
                sb_putc(out, c);
        }
}

/* append to a printf spec buffer without overflowing it */
static void spec_put(char* nonnull spec, int* nonnull n, char c)
{
        if (*n < 63)
                spec[(*n)++] = c;
}

/* bash printf: an argument beginning with ' or " evaluates to the
 * numeric value of the following character. Trailing garbage sets *err
 * (the value is still used), like bash. */
static intmax_t printf_num_arg(const char* nonnull arg, int* nonnull err, int uns)
{
        if ((arg[0] == '\'' || arg[0] == '"') && !arg[1])
                return 0; /* lone quote: zero code point */
        if ((arg[0] == '\'' || arg[0] == '"') && arg[1]) {
                mbstate_t st;
                memset(&st, 0, sizeof(st));
                wchar_t wc;
                size_t r = mbrtowc(&wc, arg + 1, MB_CUR_MAX, &st);
                if (r == (size_t)-1 || r == (size_t)-2 || r == 0)
                        return (unsigned char)arg[1];
                return (intmax_t)wc;
        }
        char* nullable end = NULL;
        errno = 0;
        intmax_t v = uns ? (intmax_t)strtoumax(arg, &end, 0) : strtoimax(arg, &end, 0);
        if (end == arg) {
                *err = 1;
                return 0;
        }
        if (errno == ERANGE || (end && *end))
                *err = 1;
        return v;
}

int bi_printf(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        if (argc < 2) {
                fputs("printf: usage: printf [-v var] format [arguments]\n", stderr);
                return 2;
        }
        int argi = 1;
        int num_err = 0;
        int fmt_err = 0;
        const char* nullable varname = NULL;
        while (argi < argc) {
                const char* nonnull a = argv[argi];
                if (!strcmp(a, "--")) {
                        argi++;
                        break;
                }
                if (a[0] != '-' || !a[1])
                        break; /* the format (or "-") */
                if (!strncmp(a, "-v", 2)) {
                        if (a[2]) {
                                varname = a + 2;
                                argi++;
                        } else if (argi + 1 < argc) {
                                varname = argv[argi + 1];
                                argi += 2;
                        } else {
                                warnx_("printf: -v: option requires an argument");
                                fputs("printf: usage: printf [-v var] format [arguments]\n", stderr);
                                return 2;
                        }
                        continue;
                }
                warnx_("printf: %s: invalid option", a);
                fputs("printf: usage: printf [-v var] format [arguments]\n", stderr);
                return 2;
        }
        if (varname) {
                int ok = varname[0] == '_' || isalpha((unsigned char)varname[0]);
                const char* nonnull q = varname + 1;
                for (; ok && *q && *q != '['; q++)
                        if (!(*q == '_' || isalnum((unsigned char)*q)))
                                ok = 0;
                if (ok && *q == '[') {
                        /* a subscript must be non-empty and close at the end */
                        const char* nullable rb = strchr(q, ']');
                        if (!rb || rb[1] || rb == q + 1)
                                ok = 0;
                }
                if (!ok) {
                        warnx_("printf: `%s': not a valid identifier", varname);
                        return 2;
                }
        }
        if (argi >= argc) {
                fputs("printf: usage: printf [-v var] format [arguments]\n", stderr);
                return 2;
        }
        const char* nonnull fmt = argv[argi++];
        strbuf out;
        sb_init(&out);

        do {
                int arg_before = argi;
                const char* nonnull p = fmt;
                while (*p) {
                        if (*p == '\\') {
                                if (put_escape(&p, &out, 1))
                                        goto done;
                                continue;
                        }
                        if (*p != '%') {
                                sb_putc(&out, *p++);
                                continue;
                        }
                        if (p[1] == '%') {
                                sb_putc(&out, '%');
                                p += 2;
                                continue;
                        }
                        char flags[8];
                        int nf = 0;
                        int left = 0, width = 0, prec = -1;
                        int has_prec = 0;
                        p++;
                        while (*p && strchr("#0-+ '", *p)) {
                                if (*p == '-')
                                        left = 1;
                                int seen = 0;
                                for (int k = 0; k < nf; k++)
                                        if (flags[k] == *p)
                                                seen = 1;
                                if (!seen && nf < (int)sizeof(flags))
                                        flags[nf++] = *p;
                                p++;
                        }
                        if (*p == '*') {
                                intmax_t wv = 0;
                                int ok = 1;
                                if (argi < argc)
                                        ok = sh_parse_int(argv[argi++], 10, INT_MIN, INT_MAX, &wv);
                                if (!ok) {
                                        num_err = 1;
                                        wv = 0;
                                }
                                if (wv < 0) {
                                        left = 1;
                                        width = wv == INT_MIN ? INT_MAX : (int)-wv;
                                } else {
                                        width = (int)wv;
                                }
                                p++;
                        } else if (isdigit((unsigned char)*p)) {
                                while (isdigit((unsigned char)*p)) {
                                        int d = *p++ - '0';
                                        if (width > (INT_MAX - d) / 10) {
                                                warnx_("printf: Value too large for defined data type");
                                                fmt_err = 1;
                                                goto done;
                                        }
                                        width = width * 10 + d;
                                }
                        }
                        if (*p == '.') {
                                has_prec = 1;
                                p++;
                                if (*p == '*') {
                                        intmax_t pv = 0;
                                        int ok = 1;
                                        if (argi < argc)
                                                ok = sh_parse_int(argv[argi++], 10, INT_MIN, INT_MAX, &pv);
                                        if (!ok) {
                                                num_err = 1;
                                                pv = -1;
                                        }
                                        if (pv >= 0)
                                                prec = (int)pv;
                                        else
                                                has_prec = 0; /* negative *: omitted */
                                        p++;
                                } else {
                                        prec = 0;
                                        while (isdigit((unsigned char)*p)) {
                                                int d = *p++ - '0';
                                                if (prec > (INT_MAX - d) / 10) {
                                                        warnx_("printf: Value too large for defined data type");
                                                        fmt_err = 1;
                                                        goto done;
                                                }
                                                prec = prec * 10 + d;
                                        }
                                }
                        }
                        while (*p && strchr("hlLjzt", *p))
                                p++;
                        if (*p == '(') {
                                /* %(strftime-format)T, possibly with a width */
                                const char* nonnull fs = p + 1;
                                const char* nullable fe = strchr(fs, ')');
                                if (fe && fe[1] == 'T') {
                                        char tfmt[128];
                                        size_t fl = (size_t)(fe - fs);
                                        if (fl >= sizeof(tfmt))
                                                fl = sizeof(tfmt) - 1;
                                        memcpy(tfmt, fs, fl);
                                        tfmt[fl] = 0;
                                        p = fe + 2;
                                        time_t tval;
                                        if (argi < argc) {
                                                const char* nonnull as = argv[argi++];
                                                tval = (time_t)strtoll(as, NULL, 10);
                                                if (tval == (time_t)-1)
                                                        tval = time(NULL);
                                                else if (tval == (time_t)-2)
                                                        tval = sh->start_time;
                                        } else {
                                                tval = time(NULL);
                                        }
                                        /* only an exported TZ reaches the
                                         * environment (bash) */
                                        var* nullable tzv = var_find(sh->scope, "TZ");
                                        if (tzv && (tzv->attrs & V_EXPORT) && tzv->value)
                                                setenv("TZ", tzv->value, 1);
                                        tzset();
                                        struct tm tmv;
                                        /* bash's result buffer is 128 bytes:
                                         * a longer result prints nothing */
                                        char tbuf[128];
                                        size_t tl = localtime_r(&tval, &tmv)
                                                        ? strftime(tbuf, sizeof(tbuf), tfmt, &tmv)
                                                        : 0;
                                        if (prec >= 0 && (size_t)prec < tl)
                                                tl = (size_t)prec;
                                        if (tl) {
                                                if (width > 0)
                                                        sb_printf(&out, left ? "%-*.*s" : "%*.*s",
                                                                  width, (int)tl, tbuf);
                                                else
                                                        sb_putn(&out, tbuf, tl);
                                        }
                                        continue;
                                }
                        }
                        char conv = *p ? *p++ : 0;
                        char spec[64];
                        int n = 0;
                        spec_put(spec, &n, '%');
                        int numeric = conv && strchr("diuoxXfFeEgGaA", conv);
                        for (int k = 0; k < nf; k++) {
                                char f = flags[k];
                                if (f == '-')
                                        continue;
                                if (!numeric && !(f == '0'))
                                        continue;
                                spec_put(spec, &n, f);
                        }
                        if (left)
                                spec_put(spec, &n, '-');
                        if (width > 0) {
                                char nb[16];
                                int nl = snprintf(nb, sizeof(nb), "%d", width);
                                for (int k = 0; k < nl; k++)
                                        spec_put(spec, &n, nb[k]);
                        }
                        if (has_prec && prec >= 0) {
                                spec_put(spec, &n, '.');
                                char pb[16];
                                int pl = snprintf(pb, sizeof(pb), "%d", prec);
                                for (int k = 0; k < pl; k++)
                                        spec_put(spec, &n, pb[k]);
                        }
                        int have_arg = argi < argc;
                        const char* nonnull arg = have_arg ? argv[argi++] : "";
                        char* nullable endp = NULL;
                        switch (conv) {
                        case 's':
                                spec[n++] = 's';
                                spec[n] = 0;
                                sb_printf(&out, spec, arg);
                                break;
                        case 'b': {
                                strbuf tb;
                                sb_init(&tb);
                                int stop = 0;
                                const char* nonnull q = arg;
                                while (*q) {
                                        if (*q == '\\') {
                                                if (put_escape(&q, &tb, 0)) {
                                                        stop = 1; /* \c stops all output */
                                                        break;
                                                }
                                        } else {
                                                sb_putc(&tb, *q++);
                                        }
                                }
                                size_t tl = tb.len;
                                char* nonnull ts = sb_finish(&tb);
                                if (prec >= 0 && (size_t)prec < tl)
                                        tl = (size_t)prec;
                                int pad = width > (int)tl ? width - (int)tl : 0;
                                if (!left)
                                        for (int k = 0; k < pad; k++)
                                                sb_putc(&out, ' ');
                                /* byte-wise: %b may contain NUL */
                                sb_putn(&out, ts, tl);
                                if (left)
                                        for (int k = 0; k < pad; k++)
                                                sb_putc(&out, ' ');
                                free(ts);
                                if (stop)
                                        goto done;
                                break;
                        }
                        case 'q': {
                                char* nonnull qq = q_quote(arg);
                                spec[n++] = 's';
                                spec[n] = 0;
                                sb_printf(&out, spec, qq);
                                free(qq);
                                break;
                        }
                        case 'Q':
                                q_backslash(&out, arg);
                                break;
                        case 'd':
                        case 'i': {
                                int nerr = 0;
                                intmax_t nv = have_arg ? printf_num_arg(arg, &nerr, 0) : 0;
                                num_err |= nerr;
                                spec[n++] = 'j';
                                spec[n++] = 'd';
                                spec[n] = 0;
                                sb_printf(&out, spec, nv);
                                break;
                        }
                        case 'u':
                        case 'o':
                        case 'x':
                        case 'X': {
                                int nerr = 0;
                                intmax_t nv = have_arg ? printf_num_arg(arg, &nerr, 1) : 0;
                                num_err |= nerr;
                                spec[n++] = 'j';
                                spec[n++] = conv;
                                spec[n] = 0;
                                sb_printf(&out, spec, (uintmax_t)nv);
                                break;
                        }
                        case 'c':
                        case 'C':
                                /* bash prints the first byte for %C too */
                                spec[n++] = 'c';
                                spec[n] = 0;
                                sb_printf(&out, spec, arg[0]);
                                break;
                        case 'S':
                                spec[n++] = 's';
                                spec[n] = 0;
                                sb_printf(&out, spec, arg);
                                break;
                        case 'n': {
                                if (!sh_is_valid_name(arg)) {
                                        warnx_("printf: `%s': not a valid identifier", arg);
                                        fmt_err = 1;
                                        break;
                                }
                                char nb[32];
                                snprintf(nb, sizeof(nb), "%zu", out.len);
                                (void)assign_name_value(sh, arg, nb);
                                break;
                        }
                        case 'f':
                        case 'F':
                        case 'e':
                        case 'E':
                        case 'g':
                        case 'G':
                        case 'a':
                        case 'A': {
                                double dv = 0.0;
                                long double lv = 0.0L;
                                if (have_arg) {
                                        errno = 0;
                                        endp = NULL;
                                        if (sh->opts.posix)
                                                dv = strtod(arg, &endp);
                                        else
                                                lv = strtold(arg, &endp);
                                        if (!*arg || endp == arg || (endp && *endp) ||
                                            errno == ERANGE) {
                                                warnx_("printf: %s: invalid number", arg);
                                                num_err = 1;
                                        }
                                }
                                if (sh->opts.posix) {
                                        spec[n++] = conv == 'F' ? 'f' : conv;
                                        spec[n] = 0;
                                        sb_printf(&out, spec, dv);
                                } else {
                                        spec[n++] = 'L';
                                        spec[n++] = conv == 'F' ? 'f' : conv;
                                        spec[n] = 0;
                                        sb_printf(&out, spec, lv);
                                }
                                break;
                        }
                        default:
                                /* bash stops output at an invalid conversion */
                                warnx_("printf: `%c': invalid format character", conv);
                                fmt_err = 1;
                                goto done;
                        }
                }
                if (argi == arg_before)
                        break; /* format consumed no argument: avoid looping */
        } while (argi < argc);

done:
        int noassign = 0;
        int assign_err = 0;
        if (varname) {
                noassign = sh_var_noassign(sh, varname);
                if (!noassign)
                        assign_err = assign_name_value(sh, varname, out.s ? out.s : "") != 0;
        } else {
                if (out.len)
                        fwrite(out.s, 1, out.len, stdout);
        }
        sb_free(&out);
        if (fflush(stdout) != 0 || ferror(stdout)) {
                warnx_("printf: write error: %s", strerror(errno));
                clearerr(stdout);
                return 1;
        }
        return (num_err || fmt_err || noassign || assign_err) ? 1 : 0;
}
