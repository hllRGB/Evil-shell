// vim: set sw=8 ts=8 et:
#include "builtins.h"

#include "exec.h"
#include "expand.h"

#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <wchar.h>

static int read_one(shell* sh, int fd, char* c, int timeout_ms)
{
        for (;;) {
                if (timeout_ms >= 0) {
                        struct pollfd pfd = {.fd = fd, .events = POLLIN};
                        int r = poll(&pfd, 1, timeout_ms);
                        if (r == 0)
                                return -2; /* timeout */
                        if (r < 0) {
                                if (errno != EINTR)
                                        return -1;
                                goto interrupted;
                        }
                }
                ssize_t n = read(fd, c, 1);
                if (n == 1)
                        return 1;
                if (n == 0)
                        return 0;
                if (errno != EINTR)
                        return -1;
        interrupted:
                {
                        int sig = (int)sh->last_signal;
                        sh->last_signal = 0;
                        sh_run_pending_traps(sh);
                        if (sig == SIGINT || sig == SIGQUIT || sig == SIGTERM)
                                return -(128 + sig); /* interrupted by the user */
                                                     /* other trapped signal: retry */
                }
        }
}

static int is_ifs(const char* ifs, char c)
{
        return strchr(ifs, c) != NULL;
}

static int set_var_str(shell* sh, const char* name, const char* val)
{
        var* v = var_find(sh->scope, name);
        if (v && (v->attrs & V_READONLY)) {
                warnx_("%s: readonly variable", name);
                return 1;
        }
        assign_name_value(sh, name, val);
        return 0;
}

static void clear_var_array(var* v)
{
        for (size_t i = 0; i < v->array_len; i++)
                free(v->array[i]);
        free(v->array);
        v->array = NULL;
        v->array_len = 0;
}

static int is_ifs_ws_char(char c)
{
        return c == ' ' || c == '\t' || c == '\n';
}

static void strip_escapes(char* s)
{
        char* d = s;
        for (; *s; s++)
                if (*s != '\001')
                        *d++ = *s;
        *d = 0;
}

static int assign_fields(shell* sh, char* line, int nnames, char** names, var* arr,
                         int no_split)
{
        int st = 0;
        /* copy: assigning to a variable may free the IFS value */
        const char* ifs_env = no_split ? "" : var_get_str(sh->scope, "IFS");
        char* ifs_copy = xstrdup(ifs_env ? ifs_env : " \t\n");
        const char* ifs = ifs_copy;

        /* remove the escape sentinels (read without -r) and remember which
         * characters were escaped: those never act as separators */
        size_t len = strlen(line);
        char* clean = xmalloc(len + 1);
        unsigned char* prot = xmalloc(len + 1);
        size_t m = 0;
        for (size_t i = 0; line[i]; i++) {
                if (line[i] == '\001' && line[i + 1]) {
                        i++;
                        prot[m] = 1;
                } else {
                        prot[m] = 0;
                }
                clean[m++] = line[i];
        }
        clean[m] = 0;
        prot[m] = 0;
        char* p = clean;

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
                        char* start = p;
                        while (*p && !AT_DELIM(p))
                                p++;
                        char save = *p;
                        *p = 0;
                        var_array_set(arr, idx++, start);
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
                                char* val = p;
                                size_t vl = strlen(val);
                                while (vl && !prot[(size_t)(val - clean) + vl - 1] &&
                                       is_ifs(ifs, val[vl - 1]) && is_ifs_ws_char(val[vl - 1]))
                                        vl--;
                                char* s = xstrndup(val, vl);
                                st |= set_var_str(sh, names[i], s);
                                free(s);
                                break;
                        }
                        char* start = p;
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

int bi_read(shell* sh, int argc, char** argv)
{
        int raw = 0, silent = 0, fd = 0;
        int maxchars = -1, exact = 0;
        int timeout_ms = -1;
        int bad = 0;
        char delim = '\n';
        const char* prompt = NULL;
        const char* arrayname = NULL;
        int argi = 1;

        while (argi < argc && argv[argi][0] == '-' && argv[argi][1]) {
                const char* o = argv[argi] + 1;
                int needs_arg = 0;
                for (const char* q = o; *q; q++) {
                        if (*q == 'p' || *q == 'a' || *q == 'd' || *q == 'n' || *q == 'N' ||
                            *q == 't' || *q == 'u' || *q == 'i') {
                                needs_arg = 1;
                                break;
                        }
                }
                if (needs_arg && !o[1]) {
                        /* value in next argv */
                }
                while (*o) {
                        char flag = *o++;
                        switch (flag) {
                        case 'r':
                                raw = 1;
                                break;
                        case 's':
                                silent = 1;
                                break;
                        case 'e':
                                break; /* readline: ignore */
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
                                const char* val;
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
                                const char* val;
                                if (*o) {
                                        val = o;
                                        o += strlen(o);
                                } else if (argi + 1 < argc)
                                        val = argv[++argi];
                                else
                                        val = "0";
                                char* end = NULL;
                                long lv = strtol(val, &end, 10);
                                if (!*val || (end && *end) || lv < 0) {
                                        warnx_("read: %s: invalid number", val);
                                        bad = 1;
                                        lv = 0;
                                }
                                maxchars = (int)lv;
                                exact = flag == 'N';
                                break;
                        }
                        case 't': {
                                const char* val;
                                if (*o) {
                                        val = o;
                                        o += strlen(o);
                                } else if (argi + 1 < argc)
                                        val = argv[++argi];
                                else
                                        val = "0";
                                char* end = NULL;
                                double t = strtod(val, &end);
                                if (!*val || (end && *end) || t < 0) {
                                        warnx_("read: %s: invalid timeout specification", val);
                                        bad = 1;
                                        t = 0;
                                }
                                timeout_ms = (int)(t * 1000);
                                break;
                        }
                        case 'u': {
                                const char* val;
                                if (*o) {
                                        val = o;
                                        o += strlen(o);
                                } else if (argi + 1 < argc)
                                        val = argv[++argi];
                                else
                                        val = "0";
                                char* end = NULL;
                                long lv = strtol(val, &end, 10);
                                if (!*val || (end && *end)) {
                                        warnx_("read: %s: invalid file descriptor specification", val);
                                        bad = 1;
                                        lv = 0;
                                }
                                fd = (int)lv;
                                break;
                        }
                        case 'i':
                                if (*o)
                                        o += strlen(o);
                                else if (argi + 1 < argc)
                                        argi++;
                                break;
                        default:
                                break;
                        }
                }
                argi++;
        }

        if (bad)
                return 1;
        for (int i = argi; i < argc; i++) {
                const char* s = argv[i];
                int ok = s[0] == '_' || isalpha((unsigned char)s[0]);
                for (s++; ok && *s && *s != '['; s++)
                        if (!(*s == '_' || isalnum((unsigned char)*s)))
                                ok = 0;
                if (!ok) {
                        warnx_("read: `%s': not a valid identifier", argv[i]);
                        return 1;
                }
        }
        if (arrayname) {
                const char* s = arrayname;
                int ok = s[0] == '_' || isalpha((unsigned char)s[0]);
                for (s++; ok && *s && *s != '['; s++)
                        if (!(*s == '_' || isalnum((unsigned char)*s)))
                                ok = 0;
                if (!ok) {
                        warnx_("read: `%s': not a valid identifier", arrayname);
                        return 1;
                }
        }
        if (timeout_ms < 0) {
                const char* tm = var_get_str(sh->scope, "TMOUT");
                if (tm && *tm) {
                        double t = atof(tm);
                        if (t > 0)
                                timeout_ms = (int)(t * 1000);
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
        if (prompt && isatty(fd)) {
                fputs(prompt, stderr);
                fflush(stderr);
        }

        struct termios oldt, newt;
        int echo_off = 0;
        if (silent && isatty(fd)) {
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
        for (;;) {
                if (maxchars >= 0 && nread >= maxchars)
                        break;
                char c;
                int r = read_one(sh, fd, &c, timeout_ms);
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
                        int r2 = read_one(sh, fd, &d, timeout_ms);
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
                                int r2 = read_one(sh, fd, &c2, timeout_ms);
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
                                sb_putc(&line, chbuf[k]);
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
                sb_putc(&line, c);
                nread++;
                if (exact && nread >= maxchars)
                        break;
                if (!exact && maxchars >= 0 && c == delim)
                        break;
        }

        if (echo_off)
                tcsetattr(fd, TCSANOW, &oldt);

        char* text = sb_finish(&line);

        var* arr = NULL;
        if (arrayname) {
                arr = var_find(sh->scope, arrayname);
                if (arr && (arr->attrs & V_ASSOC)) {
                        warnx_("read: %s: not an indexed array", arrayname);
                        return 1;
                }
                if (arr && (arr->attrs & V_READONLY)) {
                        warnx_("%s: readonly variable", arrayname);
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
                ast = assign_fields(sh, text, nnames, argv + argi, arr, exact);
        } else {
                strip_escapes(text);
                var* rv = var_find(sh->scope, "REPLY");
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
