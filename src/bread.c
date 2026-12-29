// vim: set sw=8 ts=8 et:
#include "builtins.h"

#include "evil_readline.h"
#include "exec.h"
#include "expand.h"

/* buffered source for the read builtin. only regular files are read ahead;
 * pipes and ttys stay byte-wise so nothing beyond the delimiter is consumed,
 * and the unused tail of a regular file is seeked back on finish. */

static int64_t mono_ms(void)
{
        struct timespec ts;
        if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
                return 0;
        return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void reader_init(bread_reader* nonnull r, int fd)
{
        struct stat st;
        r->fd = fd;
        r->deadline = -1;
        r->pos = 0;
        r->len = 0;
        r->seekable = fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
}

static void reader_finish(bread_reader* nonnull r)
{
        if (r->seekable && r->pos < r->len)
                (void)lseek(r->fd, -(off_t)(r->len - r->pos), SEEK_CUR);
        r->pos = 0;
        r->len = 0;
}

static int read_one(shell* nonnull sh, bread_reader* nonnull r, char* nonnull c, int timeout_ms)
{
        for (;;) {
                if (r->pos < r->len) {
                        *c = r->buf[r->pos++];
                        return 1;
                }
                if (timeout_ms >= 0) {
                        int64_t rem = r->deadline - mono_ms();
                        if (rem < 0)
                                return -2; /* timeout */
                        int wait_ms = rem > INT_MAX ? INT_MAX : (int)rem;
                        struct pollfd pfd = {.fd = r->fd, .events = POLLIN};
                        int pr = poll(&pfd, 1, wait_ms);
                        if (pr == 0)
                                return -2; /* timeout */
                        if (pr < 0) {
                                if (errno != EINTR)
                                        return -1;
                                goto interrupted;
                        }
                }
                size_t want = r->seekable ? sizeof r->buf : 1;
                ssize_t n = read(r->fd, r->buf, want);
                if (n > 0) {
                        r->pos = 0;
                        r->len = (size_t)n;
                        *c = r->buf[r->pos++];
                        return 1;
                }
                if (n == 0)
                        return 0;
                if (errno != EINTR)
                        return -1;
        interrupted:
                {
                        int sig = (int)sh->ts.last_signal;
                        sh->ts.last_signal = 0;
                        sh_run_pending_traps(sh);
                        if (sh->xs.flow_kind != EXN_NONE)
                                return -1; /* let read restore terminal state */
                        if (sig == SIGINT || sig == SIGQUIT || sig == SIGTERM)
                                return -(128 + sig); /* interrupted by the user */
                                                     /* other trapped signal: retry */
                }
        }
}

static int is_ifs(const char* nonnull ifs, char c)
{
        return strchr(ifs, c) != NULL;
}

static int set_var_str(shell* nonnull sh, const char* nonnull name, const char* nonnull val)
{
        return assign_name_value(sh, name, val) ? 1 : 0;
}

static void clear_var_array(var* nonnull v)
{
        var_array_clear(v);
}

static int is_ifs_ws_char(char c)
{
        return c == ' ' || c == '\t' || c == '\n';
}

static void strip_escapes(char* nonnull s)
{
        char* nonnull d = s;
        for (; *s; s++) {
                if (*s == '\001') {
                        if (!s[1])
                                break;
                        s++;
                }
                *d++ = *s;
        }
        *d = 0;
}

/* literal 0x01 is doubled so it cannot be mistaken for the escape marker */
static void put_line_char(strbuf* nonnull b, char c)
{
        if (c == '\001')
                sb_putc(b, '\001');
        sb_putc(b, c);
}

static int assign_fields(shell* nonnull sh, char* nonnull line, int nnames, char* nullable* nonnull names, var* nullable arr,
                         int no_split, int raw)
{
        int st = 0;
        /* copy: assigning to a variable may free the IFS value */
        const char* nullable ifs_env = no_split ? "" : var_get_str(sh->scope, "IFS");
        char* nonnull ifs_copy = xstrdup(ifs_env ? ifs_env : " \t\n");
        const char* nonnull ifs = ifs_copy;

        /* remove the escape sentinels (read without -r) and remember which
         * characters were escaped: those never act as separators */
        size_t len = strlen(line);
        char* nonnull clean = xmalloc(len + 1);
        unsigned char* nonnull prot = xmalloc(len + 1);
        size_t m = 0;
        for (size_t i = 0; line[i]; i++) {
                if (line[i] == '\001' && line[i + 1]) {
                        i++;
                        prot[m] = raw ? 0 : 1;
                } else {
                        prot[m] = 0;
                }
                clean[m++] = line[i];
        }
        clean[m] = 0;
        prot[m] = 0;
        char* nonnull p = clean;

#define AT_DELIM(q) (!prot[(size_t)((q) - clean)] && is_ifs(ifs, *(q)))

        if (arr) {
                /* bash replaces the array contents; POSIX field splitting */
                clear_var_array(arr);
                size_t idx = 0;
                for (;;) {
                        while (*p && AT_DELIM(p) && is_ifs_ws_char(*p))
                                p++;
                        if (!*p)
                                break;
                        char* nonnull start = p;
                        while (*p && !AT_DELIM(p))
                                p++;
                        char save = *p;
                        *p = 0;
                        int app = 0;
                        char* nonnull cv = sh_convert_value(sh, arr, start, &app);
                        var_array_set(arr, idx++, cv);
                        free(cv);
                        *p = save;
                        if (!*p)
                                break;
                        if (is_ifs_ws_char(*p)) {
                                while (*p && AT_DELIM(p) && is_ifs_ws_char(*p))
                                        p++;
                                if (*p && AT_DELIM(p) && !is_ifs_ws_char(*p))
                                        p++;
                                if (!*p)
                                        break;
                        } else {
                                p++;
                                if (!*p)
                                        break;
                        }
                }
        } else {
                for (int i = 0; i < nnames; i++) {
                        while (*p && AT_DELIM(p) && is_ifs_ws_char(*p))
                                p++;
                        if (i == nnames - 1) {
                                char* nonnull val = p;
                                size_t vl = strlen(val);
                                while (vl && !prot[(size_t)(val - clean) + vl - 1] &&
                                       is_ifs(ifs, val[vl - 1]) && is_ifs_ws_char(val[vl - 1]))
                                        vl--;
                                char* nonnull s = xstrndup(val, vl);
                                st |= set_var_str(sh, names[i], s);
                                free(s);
                                break;
                        }
                        char* nonnull start = p;
                        while (*p && !AT_DELIM(p))
                                p++;
                        char save = *p;
                        *p = 0;
                        st |= set_var_str(sh, names[i], start);
                        *p = save;
                        if (!*p) {
                                for (int k = i + 1; k < nnames; k++)
                                        st |= set_var_str(sh, names[k], "");
                                break;
                        }
                        if (is_ifs_ws_char(*p)) {
                                while (*p && AT_DELIM(p) && is_ifs_ws_char(*p))
                                        p++;
                                if (*p && AT_DELIM(p) && !is_ifs_ws_char(*p))
                                        p++;
                        } else {
                                p++;
                        }
                }
        }
#undef AT_DELIM
        free(prot);
        free(clean);
        free(ifs_copy);
        return st;
}

int bi_read(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int raw = 0, silent = 0, fd = 0;
        int maxchars = -1, exact = 0;
        int timeout_ms = -1;
        int bad = 0;
        int edit = 0, use_bash_completion = 0;
        char delim = '\n';
        const char* nullable prompt = NULL;
        const char* nullable itext = NULL;
        const char* nullable arrayname = NULL;
        int argi = 1;

        while (argi < argc && argv[argi][0] == '-' && argv[argi][1]) {
                if (!strcmp(argv[argi], "--")) {
                        argi++;
                        break;
                }
                const char* nonnull o = argv[argi] + 1;
                while (*o) {
                        char flag = *o++;
                        if ((flag == 'p' || flag == 'a' || flag == 'd' || flag == 'n' ||
                             flag == 'N' || flag == 't' || flag == 'u' || flag == 'i') &&
                            !*o && argi + 1 >= argc) {
                                warnx_("read: -%c: option requires an argument", flag);
                                bad = 2;
                                break;
                        }
                        switch (flag) {
                        case 'r':
                                raw = 1;
                                break;
                        case 's':
                                silent = 1;
                                break;
                        case 'e':
                                edit = 1;
                                break;
                        case 'E':
                                edit = 1;
                                use_bash_completion = 1;
                                break;
                        case 'p':
                                if (*o) {
                                        prompt = o;
                                        o += strlen(o);
                                } else if (argi + 1 < argc)
                                        prompt = argv[++argi];
                                break;
                        case 'a':
                                if (*o) {
                                        arrayname = o;
                                        o += strlen(o);
                                } else if (argi + 1 < argc)
                                        arrayname = argv[++argi];
                                break;
                        case 'd': {
                                const char* nonnull val;
                                if (*o) {
                                        val = o;
                                        o += strlen(o);
                                } else if (argi + 1 < argc)
                                        val = argv[++argi];
                                else
                                        val = "";
                                delim = val[0];
                                break;
                        }
                        case 'n':
                        case 'N': {
                                const char* nonnull val;
                                if (*o) {
                                        val = o;
                                        o += strlen(o);
                                } else if (argi + 1 < argc)
                                        val = argv[++argi];
                                else
                                        val = "0";
                                intmax_t lv = 0;
                                if (!sh_parse_int(val, 10, 0, INT_MAX, &lv)) {
                                        warnx_("read: %s: invalid number", val);
                                        bad = 1;
                                        lv = 0;
                                }
                                maxchars = (int)lv;
                                exact = flag == 'N';
                                break;
                        }
                        case 't': {
                                const char* nonnull val;
                                if (*o) {
                                        val = o;
                                        o += strlen(o);
                                } else if (argi + 1 < argc)
                                        val = argv[++argi];
                                else
                                        val = "0";
                                char* nullable end = NULL;
                                double t = strtod(val, &end);
                                if (!*val || (end && *end) || !isfinite(t) || t < 0 ||
                                    t > (double)INT_MAX / 1000.0) {
                                        warnx_("read: %s: invalid timeout specification", val);
                                        bad = 1;
                                        t = 0;
                                }
                                timeout_ms = (int)(t * 1000.0);
                                break;
                        }
                        case 'u': {
                                const char* nonnull val;
                                if (*o) {
                                        val = o;
                                        o += strlen(o);
                                } else if (argi + 1 < argc)
                                        val = argv[++argi];
                                else
                                        val = "0";
                                intmax_t lv = 0;
                                if (!sh_parse_int(val, 10, 0, INT_MAX, &lv)) {
                                        warnx_("read: %s: invalid file descriptor specification", val);
                                        bad = 1;
                                        lv = 0;
                                }
                                fd = (int)lv;
                                break;
                        }
                        case 'i':
                                if (*o) {
                                        itext = o;
                                        o += strlen(o);
                                } else if (argi + 1 < argc) {
                                        itext = argv[++argi];
                                }
                                break;
                        default:
                                warnx_("read: -%c: invalid option", flag);
                                bad = 2;
                                break;
                        }
                        if (bad)
                                break;
                }
                argi++;
        }

        if (bad)
                return bad;
        for (int i = argi; i < argc; i++) {
                const char* nonnull s = argv[i];
                int ok = s[0] == '_' || isalpha((unsigned char)s[0]);
                for (s++; ok && *s && *s != '['; s++)
                        if (!(*s == '_' || isalnum((unsigned char)*s)))
                                ok = 0;
                if (!ok) {
                        warnx_("read: `%s': not a valid identifier", argv[i]);
                        return 1;
                }
        }
        if (arrayname && !sh_is_valid_name(arrayname)) {
                warnx_("read: `%s': not a valid identifier", arrayname);
                return 1;
        }
        if (timeout_ms < 0) {
                const char* nullable tm = var_get_str(sh->scope, "TMOUT");
                if (tm && *tm) {
                        double t = atof(tm);
                        if (isfinite(t) && t > 0 && t <= (double)INT_MAX / 1000.0)
                                timeout_ms = (int)(t * 1000.0);
                }
        }
        if (fd < 0 || fcntl(fd, F_GETFD) < 0) {
                warnx_("read: %d: invalid file descriptor: %s", fd, strerror(errno));
                return 1;
        }
        if (timeout_ms == 0) {
                /* -t 0: report readiness only, never consume input (bash) */
                struct pollfd pfd = {.fd = fd, .events = POLLIN};
                int r = poll(&pfd, 1, 0);
                return r > 0 && (pfd.revents & POLLIN) ? 0 : 1;
        }
        int input_is_tty = isatty(fd);
        if ((prompt || edit || silent) && !input_is_tty) {
                prompt = NULL;
                edit = silent = 0;
                itext = NULL;
        }
        if (edit && !evil_readline_is_enabled()) {
                edit = 0;
                itext = NULL;
        }
        bread_reader rd;
        reader_init(&rd, fd);
        if (timeout_ms >= 0)
                rd.deadline = mono_ms() + timeout_ms;
        if (prompt && input_is_tty && !edit) {
                fputs(prompt, stderr);
                fflush(stderr);
        }

        struct termios oldt, newt;
        int echo_off = 0;
        if (silent && input_is_tty) {
                if (tcgetattr(fd, &oldt) == 0) {
                        newt = oldt;
                        newt.c_lflag &= ~(tcflag_t)(ECHO);
                        tcsetattr(fd, TCSANOW, &newt);
                        echo_off = 1;
                }
        }

        strbuf line;
        sb_init(&line);
        int nread = 0;
        int status = 0;
        int eof = 0;
        if (edit && !(maxchars == 0)) {
                FILE* nonnull fp = stdin;
                int close_fp = 0;
                if (fd != 0) {
                        int fd2 = dup(fd);
                        fp = fd2 >= 0 ? fdopen(fd2, "r") : NULL;
                        if (!fp) {
                                if (fd2 >= 0)
                                        close(fd2);
                                if (echo_off)
                                        tcsetattr(fd, TCSANOW, &oldt);
                                sb_free(&line);
                                warnx_("read: %d: %s", fd, strerror(errno));
                                return 1;
                        }
                        close_fp = 1;
                }
                evil_readline_edit_opts eopts = {
                    .prompt = prompt,
                    .initial = itext,
                    .use_bash_completion = use_bash_completion,
                    .nchars = maxchars > 0 ? maxchars : 0,
                    .delim = (unsigned char)delim,
                    .timeout_ms = timeout_ms > 0 ? timeout_ms : 0,
                };
                int timed_out = 0;
                char* nullable rl = evil_readline_read_edit(fp, &eopts, &timed_out);
                if (close_fp)
                        fclose(fp);
                if (timed_out) {
                        status = 142;
                } else if (!rl) {
                        eof = 1;
                } else if (raw) {
                        for (const char* nonnull p = rl; *p; p++)
                                put_line_char(&line, *p);
                } else {
                        for (const char* nonnull p = rl; *p; p++) {
                                if (*p == '\\' && p[1]) {
                                        p++;
                                        sb_putc(&line, '\001');
                                        sb_putc(&line, *p);
                                } else if (*p != '\\') {
                                        put_line_char(&line, *p);
                                }
                        }
                }
                free(rl);
                nread = (int)line.len;
        } else
                for (;;) {
                        if (maxchars >= 0 && nread >= maxchars)
                                break;
                        char c;
                        int r = read_one(sh, &rd, &c, timeout_ms);
                        if (r == -2) {
                                status = 142;
                                break;
                        }
                        if (r < -2) {
                                status = -r;
                                break;
                        }
                        if (r <= 0) {
                                eof = 1;
                                if (r < 0)
                                        status = 1;
                                break;
                        }
                        if (c == '\0' && delim != '\0')
                                continue; /* bash skips NUL bytes */
                        int escaped = 0;
                        if (!raw && c == '\\') {
                                char d;
                                int r2 = read_one(sh, &rd, &d, timeout_ms);
                                if (r2 < -2) {
                                        status = -r2;
                                        break;
                                }
                                if (r2 <= 0) {
                                        eof = 1;
                                        break;
                                }
                                if (d == '\n')
                                        continue; /* line continuation */
                                c = d;
                                escaped = 1;
                        }
                        if (maxchars >= 0) {
                                /* -n/-N count characters, not bytes */
                                char chbuf[MB_LEN_MAX];
                                size_t chn = 0;
                                chbuf[chn++] = c;
                                int complete = 0;
                                while (!complete) {
                                        mbstate_t mst;
                                        memset(&mst, 0, sizeof(mst));
                                        wchar_t wc;
                                        size_t rr = mbrtowc(&wc, chbuf, chn, &mst);
                                        if (rr != (size_t)-2) {
                                                break;
                                        }
                                        char c2;
                                        int r2 = read_one(sh, &rd, &c2, timeout_ms);
                                        if (r2 < -2) {
                                                status = -r2;
                                                break;
                                        }
                                        if (r2 <= 0) {
                                                eof = 1;
                                                if (r2 < 0)
                                                        status = 1;
                                                break;
                                        }
                                        if (chn < sizeof(chbuf))
                                                chbuf[chn++] = c2;
                                }
                                if (status >= 128)
                                        break;
                                if (!exact && !escaped && chn == 1 && chbuf[0] == delim)
                                        break;
                                if (escaped)
                                        sb_putc(&line, '\001');
                                for (size_t k = 0; k < chn; k++)
                                        put_line_char(&line, chbuf[k]);
                                nread++;
                                continue;
                        }
                        if (!exact && !escaped && c == delim)
                                break;
                        if (escaped) {
                                /* protect from field splitting (removed later) */
                                sb_putc(&line, '\001');
                                sb_putc(&line, c);
                                nread++;
                                continue;
                        }
                        put_line_char(&line, c);
                        nread++;
                        if (exact && nread >= maxchars)
                                break;
                }

        reader_finish(&rd);

        if (echo_off)
                tcsetattr(fd, TCSANOW, &oldt);

        char* nonnull text = sb_finish(&line);

        var* nullable arr = NULL;
        if (arrayname) {
                if (sh_var_noassign(sh, arrayname)) {
                        free(text);
                        return 1;
                }
                arr = var_find(sh->scope, arrayname);
                if (arr && (arr->attrs & V_ASSOC)) {
                        warnx_("read: %s: not an indexed array", arrayname);
                        free(text);
                        return 1;
                }
                if (arr && (arr->attrs & V_READONLY)) {
                        warnx_("%s: readonly variable", arrayname);
                        free(text);
                        return 1;
                }
                arr = var_set(sh->scope, arrayname);
                arr->attrs |= V_ARRAY;
        }
        int nnames = argc - argi;
        int ast = 0;
        if (exact && nnames > 0 && !arr) {
                /* -N assigns the raw characters without field splitting */
                strip_escapes(text);
                ast |= set_var_str(sh, argv[argi], text);
                for (int i = 1; i < nnames; i++)
                        ast |= set_var_str(sh, argv[argi + i], "");
        } else if (nnames > 0 || arr) {
                ast = assign_fields(sh, text, nnames, argv + argi, arr, exact, raw);
        } else {
                strip_escapes(text);
                var* nullable rv = var_find(sh->scope, "REPLY");
                if (rv && (rv->attrs & V_READONLY)) {
                        warnx_("REPLY: readonly variable");
                        status = 2;
                } else {
                        assign_name_value(sh, "REPLY", text);
                }
        }
        free(text);

        if (status)
                return status;
        if (ast)
                return 1;
        if (eof)
                return 1; /* EOF before a complete line (bash) */
        return 0;
}
