// vim: set sw=8 ts=8 et:
#include "builtins.h"

#include "arith.h"
#include "evil_readline.h"
#include "exec.h"
#include "expand.h"

#ifndef EVIL_ENABLE_HELP
#define EVIL_ENABLE_HELP 1
#endif

#if EVIL_ENABLE_HELP
#include "help_docs.h" /* generated from bash's builtins .def files */
#endif

#include "parser.h"

/* forward decls */
int bi_cd(shell* nonnull sh, int argc, char* nullable* nonnull argv);

#define STUB(fn, msg)                                                     \
        int fn(shell* nonnull sh, int argc, char* nullable* nonnull argv) \
        {                                                                 \
                (void)sh;                                                 \
                (void)argc;                                               \
                (void)argv;                                               \
                warnx_(msg);                                              \
                return 1;                                                 \
        }

/* ================= command / type / hash ================= */

static alias_entry* nullable g_aliases;

static const char* nonnull signal_name(int sig);

/* state of a set -o option; a few are always on (we don't model them) */
static int* nullable set_extra_opt_ptr(shell* nonnull sh, const char* nonnull name, int create);

static const builtin* nullable find_builtin_raw(const char* nonnull name);

static size_t builtin_table_size(void);

static const builtin* nonnull builtin_table_at(size_t i);

static const struct {
        const char* nonnull name;
        int sig;
} signames[] = {
    {"HUP", SIGHUP},
    {"INT", SIGINT},
    {"QUIT", SIGQUIT},
    {"ILL", SIGILL},
    {"TRAP", SIGTRAP},
    {"ABRT", SIGABRT},
    {"BUS", SIGBUS},
    {"FPE", SIGFPE},
    {"KILL", SIGKILL},
    {"USR1", SIGUSR1},
    {"SEGV", SIGSEGV},
    {"USR2", SIGUSR2},
    {"PIPE", SIGPIPE},
    {"ALRM", SIGALRM},
    {"TERM", SIGTERM},
    {"STKFLT", SIGSTKFLT},
    {"CHLD", SIGCHLD},
    {"CONT", SIGCONT},
    {"STOP", SIGSTOP},
    {"TSTP", SIGTSTP},
    {"TTIN", SIGTTIN},
    {"TTOU", SIGTTOU},
    {"URG", SIGURG},
    {"XCPU", SIGXCPU},
    {"XFSZ", SIGXFSZ},
    {"VTALRM", SIGVTALRM},
    {"PROF", SIGPROF},
    {"WINCH", SIGWINCH},
    {"IO", SIGIO},
    {"PWR", SIGPWR},
    {"SYS", SIGSYS},
};

static const char* nullable const option_names[] = {
    "allexport", "braceexpand", "emacs", "errexit", "errtrace", "functrace",
    "hashall", "histexpand", "history", "ignoreeof", "interactive-comments",
    "keyword", "monitor", "noclobber", "noexec", "noglob", "nolog", "notify",
    "nounset", "onecmd", "physical", "pipefail", "posix", "privileged",
    "verbose", "vi", "xtrace", NULL};

/* the single shopt name table: options backed by shell.shopts, plus
 * state-only extras kept in sh->extra_opts */

static const shopt_def shopt_defs[] = {
    {"extglob", offsetof(shopt_options, extglob)},
    {"nullglob", offsetof(shopt_options, nullglob)},
    {"failglob", offsetof(shopt_options, failglob)},
    {"dotglob", offsetof(shopt_options, dotglob)},
    {"nocaseglob", offsetof(shopt_options, nocaseglob)},
    {"globstar", offsetof(shopt_options, globstar)},
    {"lastpipe", offsetof(shopt_options, lastpipe)},
    {"expand_aliases", offsetof(shopt_options, expand_aliases)},
    {"sourcepath", offsetof(shopt_options, sourcepath)},
    {"inherit_errexit", offsetof(shopt_options, inherit_errexit)},
    {"huponexit", offsetof(shopt_options, huponexit)},
    {"nocasematch", offsetof(shopt_options, nocasematch)},
    {"globskipdots", offsetof(shopt_options, globskipdots)},
    {"extdebug", offsetof(shopt_options, extdebug)},
    {"xpg_echo", offsetof(shopt_options, xpg_echo)},
    {"execfail", offsetof(shopt_options, execfail)},
    {"shift_verbose", offsetof(shopt_options, shift_verbose)},
    {"localvar_inherit", offsetof(shopt_options, localvar_inherit)},
    {"localvar_unset", offsetof(shopt_options, localvar_unset)},
    {"cdable_vars", offsetof(shopt_options, cdable_vars)},
    {"promptvars", offsetof(shopt_options, promptvars)},
    {"patsub_replacement", offsetof(shopt_options, patsub_replacement)},
    {"checkwinsize", offsetof(shopt_options, checkwinsize)},
    {"autocd", offsetof(shopt_options, autocd)},
};

/* ================= jobs / wait / kill ================= */

enum { JF_STD,
       JF_LONG,
       JF_PID,
       JF_CHANGED };

static const char* nullable const shell_keywords[] = {
    "!", "{", "}", "case", "do", "done", "elif", "else", "esac", "fi",
    "for", "function", "if", "in", "select", "then", "time", "until",
    "while", "[[", "]]", NULL};

static const struct ulimit_ent ulimit_table[] = {
    {'R', RLIMIT_RTTIME, 1, "real-time non-blocking time", "microseconds"},
    {'c', RLIMIT_CORE, 512, "core file size", "blocks"},
    {'d', RLIMIT_DATA, 1024, "data seg size", "kbytes"},
    {'e', RLIMIT_NICE, 1, "scheduling priority", NULL},
    {'f', RLIMIT_FSIZE, 512, "file size", "blocks"},
    {'i', RLIMIT_SIGPENDING, 1, "pending signals", NULL},
    {'l', RLIMIT_MEMLOCK, 1024, "max locked memory", "kbytes"},
    {'m', RLIMIT_RSS, 1024, "max memory size", "kbytes"},
    {'n', RLIMIT_NOFILE, 1, "open files", NULL},
    {'p', -1, 512, "pipe size", "512 bytes"},
    {'q', RLIMIT_MSGQUEUE, 1, "POSIX message queues", "bytes"},
    {'r', RLIMIT_RTPRIO, 1, "real-time priority", NULL},
    {'s', RLIMIT_STACK, 1024, "stack size", "kbytes"},
    {'t', RLIMIT_CPU, 1, "cpu time", "seconds"},
    {'u', RLIMIT_NPROC, 1, "max user processes", NULL},
    {'v', RLIMIT_AS, 1024, "virtual memory", "kbytes"},
    {'x', RLIMIT_LOCKS, 1, "file locks", NULL},
};

/* ================= helpers ================= */

static void set_var_value(shell* nonnull sh, const char* nonnull name, const char* nullable value)
{
        var* nonnull v = var_set(sh->scope, name);
        free(v->value);
        v->value = xstrdup(value ? value : "");
        if (v->name[0] == 'L')
                sh_locale_var_changed(sh, v->name);
}

static void set_positional(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        /* the previous positional list is ours to free; entries shifted
         * away are still part of the allocation */
        if (sh->cf.argv_alloc) {
                for (size_t i = 0; i < sh->cf.argv_alloc_len; i++)
                        free(sh->cf.argv_alloc[i]);
                free(sh->cf.argv_alloc);
        }
        char* nullable* nonnull nv = xmalloc(((size_t)argc + 1) * sizeof(char*));
        for (int i = 0; i < argc; i++)
                nv[i] = xstrdup(argv[i]);
        nv[argc] = NULL;
        sh->cf.argv = nv;
        sh->cf.argc = argc;
        sh->cf.argv_alloc = nv;
        sh->cf.argv_alloc_len = (size_t)argc + 1;
}

static char* nullable search_path_mode(shell* nonnull sh, const char* nullable name, int mode)
{
        if (!name || !*name)
                return NULL;
        if (strchr(name, '/')) {
                if (access(name, mode) == 0)
                        return xstrdup(name);
                return NULL;
        }
        const char* nullable path = var_get_str(sh->scope, "PATH");
        if (!path)
                path = SH_DEFAULT_PATH;
        const char* nonnull cur = path;
        char* nullable cand;
        while ((cand = path_search_next(path, &cur, name))) {
                if (access(cand, mode) == 0)
                        return cand;
                free(cand);
        }
        return NULL;
}

static char* nullable search_path(shell* nonnull sh, const char* nonnull name)
{
        return search_path_mode(sh, name, X_OK);
}

/* command -v / type -t find readable regular files even without +x */
static char* nullable search_path_readable(shell* nonnull sh, const char* nonnull name)
{
        if (!name || !*name)
                return NULL;
        if (strchr(name, '/')) {
                struct stat st;
                if (access(name, R_OK) == 0 && stat(name, &st) == 0 && S_ISREG(st.st_mode))
                        return xstrdup(name);
                return NULL;
        }
        const char* nullable path = var_get_str(sh->scope, "PATH");
        if (!path)
                path = SH_DEFAULT_PATH;
        const char* nonnull cur = path;
        char* nullable cand;
        while ((cand = path_search_next(path, &cur, name))) {
                struct stat st;
                if (access(cand, R_OK) == 0 && stat(cand, &st) == 0 && S_ISREG(st.st_mode))
                        return cand;
                free(cand);
        }
        return NULL;
}

static int parse_trap_signal(const char* nonnull s)
{
        if (!strcmp(s, "EXIT") || !strcmp(s, "0"))
                return TRAP_EXIT;
        if (!strcmp(s, "ERR"))
                return TRAP_ERR;
        if (!strcmp(s, "DEBUG"))
                return TRAP_DEBUG;
        if (!strcmp(s, "RETURN"))
                return TRAP_RETURN;
        if (!strncasecmp(s, "SIG", 3))
                s = s + 3;
        /* realtime names: RTMIN[+N], RTMAX[-N] */
        if (!strncasecmp(s, "RTMIN", 5) || !strncasecmp(s, "RTMAX", 5)) {
                int base = !strncasecmp(s, "RTMIN", 5) ? SIGRTMIN : SIGRTMAX;
                const char* nonnull q = s + 5;
                int off = 0;
                if (*q == '+' || *q == '-') {
                        intmax_t n = 0;
                        if (!sh_parse_int(q + 1, 10, 0, 4096, &n))
                                return -999;
                        off = q[0] == '+' ? (int)n : -(int)n;
                } else if (*q) {
                        return -999;
                }
                int sig = base + off;
                return sig >= SIGRTMIN && sig <= SIGRTMAX ? sig : -999;
        }
        if (isdigit((unsigned char)s[0])) {
                intmax_t n = 0;
                if (!sh_parse_int(s, 10, 1, SH_MAX_SIG, &n))
                        return -999;
                return (int)n;
        }
        for (size_t i = 0; i < sizeof(signames) / sizeof(signames[0]); i++)
                if (!strcasecmp(signames[i].name, s))
                        return signames[i].sig;
        return -999;
}

/* name of signal I without the SIG prefix (NULL if it has none) */
static const char* nullable signal_display_name(int i, char* nonnull buf, size_t n)
{
        if (i == 32 || i == 33)
                return NULL; /* reserved by glibc */
        if (i >= SIGRTMIN && i <= SIGRTMAX) {
                if (i == SIGRTMIN)
                        snprintf(buf, n, "RTMIN");
                else if (i == SIGRTMAX)
                        snprintf(buf, n, "RTMAX");
                else if (i - SIGRTMIN <= SIGRTMAX - i)
                        snprintf(buf, n, "RTMIN+%d", i - SIGRTMIN);
                else
                        snprintf(buf, n, "RTMAX-%d", SIGRTMAX - i);
                return buf;
        }
        const char* nonnull nm = signal_name(i);
        return strcmp(nm, "?") ? nm : NULL;
}

/* bash's numbered signal table (trap -l, kill -l), five per row */
static void print_signal_table(void)
{
        int column = 0;
        for (int i = 1; i < 65; i++) {
                char nbuf[32];
                const char* nullable nm = signal_display_name(i, nbuf, sizeof(nbuf));
                if (!nm)
                        continue;
                printf("%2d) SIG%s", i, nm);
                if (++column < 5) {
                        putchar('\t');
                } else {
                        putchar('\n');
                        column = 0;
                }
        }
        if (column != 0)
                putchar('\n');
}

static const char* nonnull signal_name(int sig)
{
        if (sig == TRAP_EXIT)
                return "EXIT";
        if (sig == TRAP_ERR)
                return "ERR";
        if (sig == TRAP_DEBUG)
                return "DEBUG";
        if (sig == TRAP_RETURN)
                return "RETURN";
        for (size_t i = 0; i < sizeof(signames) / sizeof(signames[0]); i++)
                if (signames[i].sig == sig)
                        return signames[i].name;
        return "?";
}

static void put_utf8(unsigned long cp)
{
        if (cp < 0x80) {
                putchar((int)cp);
        } else if (cp < 0x800) {
                putchar((int)(0xC0 | (cp >> 6)));
                putchar((int)(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
                putchar((int)(0xE0 | (cp >> 12)));
                putchar((int)(0x80 | ((cp >> 6) & 0x3F)));
                putchar((int)(0x80 | (cp & 0x3F)));
        } else {
                putchar((int)(0xF0 | ((cp >> 18) & 0x07)));
                putchar((int)(0x80 | ((cp >> 12) & 0x3F)));
                putchar((int)(0x80 | ((cp >> 6) & 0x3F)));
                putchar((int)(0x80 | (cp & 0x3F)));
        }
}

static int echo_escapes(const char* nonnull s)
{
        while (*s) {
                if (*s != '\\') {
                        putchar(*s++);
                        continue;
                }
                s++;
                char c = *s;
                if (!c) {
                        putchar('\\'); /* trailing backslash is kept */
                        break;
                }
                s++;
                switch (c) {
                case 'a':
                        putchar('\a');
                        break;
                case 'b':
                        putchar('\b');
                        break;
                case 'c':
                        return 1;
                case 'e':
                case 'E':
                        putchar(27);
                        break;
                case 'f':
                        putchar('\f');
                        break;
                case 'n':
                        putchar('\n');
                        break;
                case 'r':
                        putchar('\r');
                        break;
                case 't':
                        putchar('\t');
                        break;
                case 'v':
                        putchar('\v');
                        break;
                case '\\':
                        putchar('\\');
                        break;
                case '0': {
                        int v = 0, k = 0;
                        while (k < 3 && *s >= '0' && *s <= '7') {
                                v = v * 8 + (*s - '0');
                                s++;
                                k++;
                        }
                        putchar(v);
                        break;
                }
                case 'x': {
                        int v = 0, k = 0;
                        while (k < 2 && isxdigit((unsigned char)*s)) {
                                v = v * 16 + (isdigit((unsigned char)*s) ? *s - '0' : tolower((unsigned char)*s) - 'a' + 10);
                                s++;
                                k++;
                        }
                        if (k == 0) {
                                /* no hex digits: passed through (bash) */
                                putchar('\\');
                                putchar('x');
                        } else {
                                putchar(v);
                        }
                        break;
                }
                case 'u':
                case 'U': {
                        int max = c == 'u' ? 4 : 8;
                        unsigned long v = 0;
                        int k = 0;
                        while (k < max && isxdigit((unsigned char)*s)) {
                                v = v * 16 + (isdigit((unsigned char)*s) ? *s - '0' : tolower((unsigned char)*s) - 'a' + 10);
                                s++;
                                k++;
                        }
                        if (k == 0) {
                                putchar('\\');
                                putchar(c);
                        } else {
                                put_utf8(v);
                        }
                        break;
                }
                default:
                        putchar('\\');
                        putchar(c);
                        break;
                }
        }
        return 0;
}

/* ================= cd / pwd ================= */

/* lexical canonicalization for cd -L: drop . and resolve .. textually */
static char* nonnull canon_logical(const char* nonnull path)
{
        size_t cap = strlen(path) / 2 + 2;
        char* nonnull* nonnull parts = xmalloc(cap * sizeof(*parts));
        size_t n = 0;
        const char* nonnull p = path;
        while (*p) {
                while (*p == '/')
                        p++;
                const char* nonnull s = p;
                while (*p && *p != '/')
                        p++;
                size_t len = (size_t)(p - s);
                if (len == 0 || (len == 1 && s[0] == '.'))
                        continue;
                if (len == 2 && s[0] == '.' && s[1] == '.') {
                        if (n)
                                n--;
                        continue;
                }
                if (n == cap) {
                        cap *= 2;
                        parts = xrealloc(parts, cap * sizeof(*parts));
                }
                parts[n++] = xstrndup(s, len);
        }
        strbuf b;
        sb_init(&b);
        for (size_t i = 0; i < n; i++) {
                sb_putc(&b, '/');
                sb_puts(&b, parts[i]);
                free(parts[i]);
        }
        free(parts);
        if (n == 0)
                sb_putc(&b, '/');
        return sb_finish(&b);
}

/* canonicalize a -L path, checking each lexical component exists */
static char* nullable canon_logical_exists(const char* nonnull path)
{
        if (path[0] != '/')
                return NULL;
        strbuf b;
        sb_init(&b);
        const char* nonnull p = path;
        while (*p) {
                while (*p == '/')
                        p++;
                const char* nonnull s = p;
                while (*p && *p != '/')
                        p++;
                size_t len = (size_t)(p - s);
                if (len == 0 || (len == 1 && s[0] == '.'))
                        continue;
                if (len == 2 && s[0] == '.' && s[1] == '.') {
                        while (b.len > 0 && b.s[b.len - 1] != '/')
                                b.len--;
                        if (b.len > 0)
                                b.len--;
                        if (b.s)
                                b.s[b.len] = '\0';
                        continue;
                }
                if (b.len == 0)
                        sb_putc(&b, '/');
                else if (b.s[b.len - 1] != '/')
                        sb_putc(&b, '/');
                sb_putn(&b, s, len);
                struct stat st;
                if (stat(b.s, &st) != 0) {
                        sb_free(&b);
                        return NULL;
                }
        }
        if (b.len == 0)
                sb_putc(&b, '/');
        return sb_finish(&b);
}

static int pwd_write(const char* nonnull path)
{
        puts(path);
        if (fflush(stdout) != 0 || ferror(stdout)) {
                warnx_("pwd: write error: %s", strerror(errno));
                clearerr(stdout);
                return 1;
        }
        return 0;
}

/* parse the break/continue count.  Returns the count; *code is the
 * builtin's status (1 when the count is out of range, breaking all
 * loops like bash).  Invalid counts are fatal in non-interactive shells. */
static int loop_count(shell* nonnull sh, int argc, char* nullable* nonnull argv, const char* nonnull name, int* nonnull code)
{
        *code = 0;
        int idx = 1;
        if (idx < argc && !strcmp(argv[idx], "--"))
                idx++;
        if (idx >= argc)
                return 1;
        if (argc - idx > 1 && sh->nest.loop > 0) {
                /* bash's no_args(): abandon the loop with EX_BADUSAGE */
                warnx_("%s: too many arguments", name);
                *code = 2;
                return sh->nest.loop;
        }
        const char* nonnull a = argv[idx];
        char* nullable end = NULL;
        errno = 0;
        long long v = strtoll(a, &end, 10);
        if (!*a || (end && *end) || errno == ERANGE) {
                warnx_("%s: %s: numeric argument required", name, a);
                sh_throw(sh, EXN_EXIT, 2, 0);
        }
        if (v <= 0) {
                warnx_("%s: %s: loop count out of range", name, a);
                *code = 1;
                return sh->nest.loop > 0 ? sh->nest.loop : 1;
        }
        return (int)v;
}

/* ================= set / shopt ================= */

static int* nullable set_option_ptr(shell* nonnull sh, const char* nonnull name)
{
        if (!strcmp(name, "errexit"))
                return &sh->opts.errexit;
        if (!strcmp(name, "nounset"))
                return &sh->opts.nounset;
        if (!strcmp(name, "xtrace"))
                return &sh->opts.xtrace;
        if (!strcmp(name, "verbose"))
                return &sh->opts.verbose;
        if (!strcmp(name, "noglob"))
                return &sh->opts.noglob;
        if (!strcmp(name, "noexec"))
                return &sh->opts.noexec;
        if (!strcmp(name, "allexport"))
                return &sh->opts.allexport;
        if (!strcmp(name, "posix"))
                return &sh->opts.posix;
        if (!strcmp(name, "monitor"))
                return &sh->opts.monitor;
        if (!strcmp(name, "notify"))
                return &sh->opts.notify;
        if (!strcmp(name, "noclobber"))
                return &sh->opts.noclobber;
        if (!strcmp(name, "onecmd"))
                return &sh->opts.onecmd;
        if (!strcmp(name, "physical"))
                return &sh->opts.physical;
        if (!strcmp(name, "pipefail"))
                return &sh->opts.pipefail;
        if (!strcmp(name, "braceexpand"))
                return &sh->opts.braceexpand;
        if (!strcmp(name, "hashall"))
                return &sh->opts.hashall;
        if (!strcmp(name, "functrace"))
                return &sh->opts.functrace;
        if (!strcmp(name, "errtrace"))
                return &sh->opts.errtrace;
        if (!strcmp(name, "keyword"))
                return &sh->opts.keyword;
        return NULL;
}

static int setopt_on(shell* nonnull sh, const char* nonnull name)
{
        if (!strcmp(name, "interactive-comments"))
                return 1;
        int* nullable p = set_option_ptr(sh, name);
        if (p)
                return *p;
        p = set_extra_opt_ptr(sh, name, 0);
        return p ? *p : 0;
}

static void print_options(shell* nonnull sh, int reusable)
{
        for (int i = 0; option_names[i]; i++) {
                int on = setopt_on(sh, option_names[i]);
                if (reusable)
                        printf("set %s %s\n", on ? "-o" : "+o", option_names[i]);
                else
                        printf("%-15s\t%s\n", option_names[i], on ? "on" : "off");
        }
}

/* set -o emacs/vi: the two modes are mutually exclusive and drive readline */
static void set_editing_option(shell* nonnull sh, const char* nonnull name, int on)
{
        int is_vi = !strcmp(name, "vi");
        int* nullable em = set_extra_opt_ptr(sh, "emacs", 1);
        int* nullable vi = set_extra_opt_ptr(sh, "vi", 1);
        if (on) {
                if (em)
                        *em = is_vi ? 0 : 1;
                if (vi)
                        *vi = is_vi ? 1 : 0;
                evil_readline_set_editing_mode(is_vi);
        } else {
                if (is_vi && vi)
                        *vi = 0;
                else if (!is_vi && em)
                        *em = 0;
        }
}

static int set_named_option(shell* nonnull sh, const char* nonnull name, int on)
{
        if (!strcmp(name, "emacs") || !strcmp(name, "vi")) {
                set_editing_option(sh, name, on);
                return 1;
        }
        int* nullable p = set_option_ptr(sh, name);
        if (!p) {
                int known = 0;
                for (int k = 0; option_names[k]; k++)
                        if (!strcmp(option_names[k], name)) {
                                known = 1;
                                break;
                        }
                if (known)
                        p = set_extra_opt_ptr(sh, name, 1);
        }
        if (!p) {
                warnx_("set: %s: invalid option name", name);
                return 0;
        }
        *p = on;
        if (!strcmp(name, "monitor"))
                sh->sess.job_control = on;
        return 1;
}

static int set_cmp_var(const void* nonnull a, const void* nonnull b)
{
        return strcmp((*(var* const*)a)->name, (*(var* const*)b)->name);
}

static int set_has_ctrl(const char* nonnull s)
{
        for (; *s; s++)
                if ((unsigned char)*s < 0x20 || *s == 0x7f)
                        return 1;
        return 0;
}

static void set_put_ctrl(const char* nonnull s)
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

static void set_put_dq(const char* nonnull s)
{
        if (set_has_ctrl(s)) {
                set_put_ctrl(s);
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

static void set_put_sq(const char* nonnull s)
{
        if (set_has_ctrl(s)) {
                set_put_ctrl(s);
                return;
        }
        int need = !*s;
        for (const char* nonnull p = s; !need && *p; p++)
                if (!(isalnum((unsigned char)*p) || strchr("_./:@%+=,-", *p)))
                        need = 1;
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

static void set_print_var(var* nonnull v)
{
        fputs(v->name, stdout);
        putchar('=');
        if (v->attrs & V_ARRAY) {
                putchar('(');
                var_array_iter it;
                intmax_t idx;
                char* nonnull av;
                var_array_iter_init(&it, v);
                int first = 1;
                while (var_array_iter_next(&it, &idx, &av)) {
                        if (!first)
                                putchar(' ');
                        first = 0;
                        printf("[%jd]=", idx);
                        set_put_dq(av);
                }
                putchar(')');
        } else if (v->attrs & V_ASSOC) {
                putchar('(');
                for (size_t i = 0; i < v->assoc_len; i++) {
                        const char* nonnull key = v->assoc[i].key;
                        int plain = 1;
                        for (const char* nonnull p = key; *p; p++)
                                if (!isalnum((unsigned char)*p) && !strchr("_.-", *p)) {
                                        plain = 0;
                                        break;
                                }
                        putchar('[');
                        if (plain)
                                fputs(key, stdout);
                        else
                                set_put_dq(key);
                        putchar(']');
                        putchar('=');
                        set_put_dq(v->assoc[i].val);
                        putchar(' ');
                }
                putchar(')');
        } else if (v->value) {
                set_put_sq(v->value);
        }
        putchar('\n');
}

/* state-only options live in one list but two namespaces: `set -o history'
 * and `shopt history' must not see each other's entries */
static int* nullable extra_opt_ptr_kind(shell* nonnull sh, const char* nonnull name, int kind,
                                        int create)
{
        for (extra_opt* nullable e = sh->extra_opts; e; e = e->next)
                if (e->kind == kind && !strcmp(e->name, name))
                        return &e->on;
        if (!create)
                return NULL;
        extra_opt* nonnull e = xcalloc(1, sizeof(*e));
        e->name = xstrdup(name);
        e->kind = kind;
        e->next = sh->extra_opts;
        sh->extra_opts = e;
        return &e->on;
}

/* shopt namespace */
static int* nullable extra_opt_ptr(shell* nonnull sh, const char* nonnull name, int create)
{
        return extra_opt_ptr_kind(sh, name, 0, create);
}

/* set -o namespace */
static int* nullable set_extra_opt_ptr(shell* nonnull sh, const char* nonnull name, int create)
{
        return extra_opt_ptr_kind(sh, name, 1, create);
}

static int* nullable shopt_ptr(shell* nonnull sh, const char* nonnull name)
{
        for (size_t i = 0; i < sizeof(shopt_defs) / sizeof(shopt_defs[0]); i++)
                if (!strcmp(shopt_defs[i].name, name))
                        return (int*)((char*)&sh->shopts + shopt_defs[i].offset);
        return NULL;
}

/* ================= trap ================= */

static const char* nonnull trap_sig_name(int sig)
{
        static char buf[32];
        if (sig == TRAP_EXIT)
                return "EXIT";
        if (sig == TRAP_ERR)
                return "ERR";
        if (sig == TRAP_DEBUG)
                return "DEBUG";
        if (sig == TRAP_RETURN)
                return "RETURN";
        char nb[32];
        const char* nullable nm = signal_display_name(sig, nb, sizeof(nb));
        snprintf(buf, sizeof(buf), "SIG%s", nm ? nm : "?");
        return buf;
}

/* inherited traps stay visible to trap listings in subshells */
static const char* nullable trap_lookup_any(shell* nonnull sh, int sig)
{
        for (int k = 0; k < sh->ts.ntrap_entries; k++)
                if (sh->ts.traps[k].sig == sig)
                        return sh->ts.traps[k].action;
        return NULL;
}

/* bash lists EXIT first, then signals ascending, then DEBUG/ERR/RETURN */
static void trap_list_one(shell* nonnull sh, int sig, int raw)
{
        const char* nullable act = trap_lookup_any(sh, sig);
        if (!act || !strcmp(act, "-"))
                return;
        if (sig == TRAP_DEBUG && !sh_debug_trap_active(sh))
                return;
        if (raw) {
                puts(act);
        } else {
                char* nonnull q = sh_quote_single(act);
                printf("trap -- %s %s\n", q, trap_sig_name(sig));
                free(q);
        }
}

static void trap_list_all(shell* nonnull sh, int raw)
{
        trap_list_one(sh, TRAP_EXIT, raw);
        for (int sig = 1; sig <= SH_MAX_SIG; sig++)
                trap_list_one(sh, sig, raw);
        trap_list_one(sh, TRAP_DEBUG, raw);
        trap_list_one(sh, TRAP_ERR, raw);
        trap_list_one(sh, TRAP_RETURN, raw);
}

static const char* nonnull sig_text(int sig, char* nonnull buf, size_t n)
{
        const char* nullable s = strsignal(sig);
        if (s)
                return s;
        snprintf(buf, n, "Signal %d", sig);
        return buf;
}

static const char* nonnull proc_status(const shell* nonnull sh, const job* nonnull j,
                                       int k, int long_fmt, char* nonnull buf, size_t n)
{
        if (j->pdone[k]) {
                int st = j->pstat[k];
                if (WIFSIGNALED(st))
                        return sig_text(WTERMSIG(st), buf, n);
                if (WIFEXITED(st)) {
                        int es = WEXITSTATUS(st);
                        if (!es)
                                return "Done";
                        if (sh->opts.posix)
                                snprintf(buf, n, "Done(%d)", es);
                        else
                                snprintf(buf, n, "Exit %d", es);
                        return buf;
                }
                return "Unknown status";
        }
        if (j->pstopped[k]) {
                if (long_fmt)
                        return sig_text(WSTOPSIG(j->pstat[k]), buf, n);
                return "Stopped";
        }
        return "Running";
}

static void job_print(const shell* nonnull sh, const job* nonnull j, int form, FILE* nonnull out)
{
        if (form == JF_PID) {
                fprintf(out, "%d\n", (int)j->pid);
                return;
        }
        char mark = j == sh->js.current                ? '+'
                    : j == sh->js.previous && !j->done ? '-'
                                                       : ' ';
        int running = !j->done && !j->stopped;
        const char* nonnull amp = running && !j->foreground ? " &" : "";
        if (form != JF_LONG) {
                char buf[64];
                const char* nonnull st;
                if (j->done)
                        st = proc_status(sh, j, j->npids - 1, 0, buf, sizeof(buf));
                else
                        st = j->stopped ? "Stopped" : "Running";
                int pad = 27 - (int)strlen(st);
                if (pad < 0)
                        pad = 0;
                fprintf(out, "[%d]%c  %s%*s%s%s\n", j->id, mark, st, pad, "",
                        j->cmd ? j->cmd : "", amp);
                return;
        }
        if (j->npids == 1) {
                char buf[64];
                const char* nonnull st = proc_status(sh, j, 0, 1, buf, sizeof(buf));
                int pad = 27 - (int)strlen(st);
                if (pad < 0)
                        pad = 0;
                fprintf(out, "[%d]%c %5d %s%*s%s%s\n", j->id, mark, (int)j->pid,
                        st, pad, "", j->pcmd && j->pcmd[0] ? j->pcmd[0] : j->cmd ? j->cmd
                                                                                 : "",
                        amp);
                return;
        }
        for (int k = 0; k < j->npids; k++) {
                char buf[64];
                const char* nonnull st = "";
                int blank = 0;
                if (k == 0)
                        st = proc_status(sh, j, k, 1, buf, sizeof(buf));
                else if (j->pdone[k] == j->pdone[0] && j->pstopped[k] == j->pstopped[0] &&
                         j->pstat[k] == j->pstat[0])
                        blank = 1;
                else
                        st = proc_status(sh, j, k, 1, buf, sizeof(buf));
                int len = (int)strlen(st);
                int pad = (blank || len == 0) ? 25 : 27 - len;
                if (pad < 0)
                        pad = 0;
                if (k == 0)
                        fprintf(out, "[%d]%c %5d ", j->id, mark, (int)j->pids[0]);
                else
                        fprintf(out, "     %5d ", (int)j->pids[k]);
                if (len) {
                        fputs(st, out);
                        fprintf(out, "%*s", pad, "");
                } else {
                        fprintf(out, "%*s", pad, "");
                }
                if (k)
                        fputs("| ", out);
                fputs(k == 0 ? (j->pcmd && j->pcmd[0] ? j->pcmd[0] : j->cmd ? j->cmd
                                                                            : "")
                             : (j->pcmd && j->pcmd[k] ? j->pcmd[k] : j->cmd ? j->cmd
                                                                            : ""),
                      out);
                if (k == j->npids - 1)
                        fputs(amp, out);
                fputc('\n', out);
        }
}

static void jobs_remove_done(shell* nonnull sh)
{
        job* nullable j = sh->js.jobs;
        while (j) {
                job* nullable n = j->next;
                if (j->done) {
                        sh_coproc_reap(sh, j);
                        sh_job_remove(sh, j);
                }
                j = n;
        }
}

static job* nullable job_by_pid(shell* nonnull sh, pid_t pid)
{
        for (job* nullable j = sh->js.jobs; j; j = j->next)
                for (int k = 0; k < j->npids; k++)
                        if (j->pids[k] == pid)
                                return j;
        return NULL;
}

/* a wait argument that is not a %job must be an unsigned decimal pid */
static int wait_pid_arg(const char* nonnull s, pid_t* nonnull out)
{
        if (!*s || !isdigit((unsigned char)s[0]))
                return 0;
        intmax_t v = 0;
        if (!sh_parse_int(s, 10, INT_MIN, INT_MAX, &v))
                return 0;
        pid_t pid = (pid_t)v;
        if ((intmax_t)pid != v)
                return 0;
        *out = pid;
        return 1;
}

static int wait_status_code(int st)
{
        return WIFEXITED(st)     ? WEXITSTATUS(st)
               : WIFSIGNALED(st) ? 128 + WTERMSIG(st)
               : WIFSTOPPED(st)  ? 128 + WSTOPSIG(st)
                                 : 1;
}

static void wait_warn_stopped(const job* nonnull j)
{
        if (j->stopped && j->npids > 0)
                warnx_("wait: warning: job %d[%d] stopped", j->id, (int)j->pids[0]);
}

static int wait_bind_pid(shell* nonnull sh, const char* nullable pvar, pid_t pid)
{
        if (!pvar)
                return 0;
        char buf[32];
        snprintf(buf, sizeof(buf), "%d", (int)pid);
        return assign_name_value(sh, pvar, buf) != 0;
}

static int wait_job_all(shell* nonnull sh, job* nonnull j, int* nonnull trap_sig)
{
        *trap_sig = 0;
        sh_reap_pending(sh);
        wait_warn_stopped(j);
        if (j->stopped)
                return 128 + j->stop_sig;
        for (int k = 0; k < j->npids; k++) {
                if (j->pdone[k])
                        continue;
                int st = 0;
                int r = sh_wait_pid(sh, j->pids[k], &st, 1, trap_sig);
                if (r == -2)
                        return 128 + *trap_sig;
                if (r != 1)
                        return 127;
                if (j->stopped)
                        return 128 + j->stop_sig;
        }
        return j->done ? wait_status_code(j->status) : 127;
}

static int wait_target_job(const wait_target* nonnull ts, int n, const job* nonnull j)
{
        if (n == 0)
                return 1;
        for (int k = 0; k < n; k++)
                if (ts[k].is_job && ts[k].job_id == j->id)
                        return 1;
        return 0;
}

static procsub* nullable procsub_by_pid(shell* nonnull sh, pid_t pid)
{
        for (procsub* nullable p = sh->js.procs; p; p = p->next)
                if (p->pid == pid)
                        return p;
        return NULL;
}

static int wait_n_done(shell* nonnull sh, const wait_target* nonnull ts, int n,
                       const char* nullable pvar, int* nonnull out)
{
        job* nullable dj = NULL;
        for (job* nullable j = sh->js.jobs; j; j = j->next)
                if (j->done && wait_target_job(ts, n, j) && (!dj || j->id < dj->id))
                        dj = j;
        if (dj) {
                int st = dj->status;
                pid_t pid = dj->pids[dj->npids - 1];
                int wb = wait_bind_pid(sh, pvar, pid);
                sh_coproc_reap(sh, dj);
                sh_job_remove(sh, dj);
                *out = wb ? 1 : wait_status_code(st);
                return 1;
        }
        if (n == 0) {
                for (procsub* nullable p = sh->js.procs; p; p = p->next) {
                        if (!p->done)
                                continue;
                        pid_t pid = p->pid;
                        int st = p->status;
                        int wb = wait_bind_pid(sh, pvar, pid);
                        sh_procsub_delete(sh, pid);
                        *out = wb ? 1 : wait_status_code(st);
                        return 1;
                }
                return 0;
        }
        for (int k = 0; k < n; k++) {
                if (ts[k].is_job)
                        continue;
                pid_t pid = ts[k].pid;
                procsub* nullable p = procsub_by_pid(sh, pid);
                if (p) {
                        if (!p->done)
                                continue;
                        int st = p->status;
                        int wb = wait_bind_pid(sh, pvar, pid);
                        sh_procsub_delete(sh, pid);
                        *out = wb ? 1 : wait_status_code(st);
                        return 1;
                }
                int st = 0;
                if (sh_reaped_lookup(sh, pid, &st)) {
                        int wb = wait_bind_pid(sh, pvar, pid);
                        *out = wb ? 1 : wait_status_code(st);
                        return 1;
                }
        }
        return 0;
}

static int wait_n_runnable(shell* nonnull sh, const wait_target* nonnull ts, int n)
{
        for (job* nullable j = sh->js.jobs; j; j = j->next)
                if (!j->done && !j->stopped && wait_target_job(ts, n, j))
                        return 1;
        if (n == 0) {
                for (procsub* nullable p = sh->js.procs; p; p = p->next)
                        if (!p->done)
                                return 1;
                return 0;
        }
        for (int k = 0; k < n; k++) {
                if (ts[k].is_job)
                        continue;
                procsub* nullable p = procsub_by_pid(sh, ts[k].pid);
                if (p && !p->done)
                        return 1;
        }
        return 0;
}

static int is_shell_keyword(const char* nonnull name)
{
        for (int i = 0; shell_keywords[i]; i++)
                if (!strcmp(shell_keywords[i], name))
                        return 1;
        return 0;
}

static const char* nullable alias_value(const char* nonnull name)
{
        for (alias_entry* nullable a = g_aliases; a; a = a->next)
                if (!strcmp(a->name, name))
                        return a->value;
        return NULL;
}

static const char* nullable command_desc(shell* nonnull sh, const char* nonnull name, char* nullable* nonnull path_out)
{
        *path_out = NULL;
        if (sh_find_function(sh, name))
                return "function";
        if (sh->shopts.expand_aliases && alias_value(name))
                return "alias";
        if (is_shell_keyword(name))
                return "keyword";
        if (find_builtin(sh, name))
                return "builtin";
        const char* nullable hp = sh_hash_get(sh, name, 0);
        if (hp) {
                *path_out = xstrdup(hp);
                return "hashed";
        }
        char* nullable p = search_path_readable(sh, name);
        if (p) {
                *path_out = p;
                return "file";
        }
        return NULL;
}

/* print every match for name (type -a); returns the number printed */
static int type_print_all(shell* nonnull sh, const char* nonnull name, int t_mode)
{
        int found = 0;
        const char* nullable av = sh->shopts.expand_aliases ? alias_value(name) : NULL;
        if (av) {
                if (t_mode)
                        printf("alias\n");
                else
                        printf("%s is aliased to `%s'\n", name, av);
                found++;
        }
        if (is_shell_keyword(name)) {
                if (t_mode)
                        printf("keyword\n");
                else
                        printf("%s is a shell keyword\n", name);
                found++;
        }
        if (sh_find_function(sh, name)) {
                if (t_mode) {
                        printf("function\n");
                } else {
                        printf("%s is a function\n", name);
                        func_entry* nullable fe = sh_find_function(sh, name);
                        if (fe)
                                sh_print_func_def(fe);
                }
                found++;
        }
        if (find_builtin(sh, name)) {
                if (t_mode)
                        printf("builtin\n");
                else
                        printf("%s is a shell builtin\n", name);
                found++;
        }
        const char* nullable pe = var_get_str(sh->scope, "PATH");
        char* nonnull copy = xstrdup(pe ? pe : "");
        char* nullable tok = NULL;
        for (char* nullable dir = strtok_r(copy, ":", &tok); dir; dir = strtok_r(NULL, ":", &tok)) {
                if (!*dir)
                        dir = ".";
                strbuf b;
                sb_init(&b);
                sb_puts(&b, dir);
                sb_putc(&b, '/');
                sb_puts(&b, name);
                char* nonnull full = sb_finish(&b);
                struct stat st;
                if (access(full, R_OK) == 0 && stat(full, &st) == 0 &&
                    S_ISREG(st.st_mode)) {
                        if (t_mode)
                                printf("file\n");
                        else
                                printf("%s is %s\n", name, full);
                        found++;
                }
                free(full);
        }
        free(copy);
        return found;
}

/* print PATH matches for name (all of them, or the first); returns count */
static int print_path_matches(shell* nonnull sh, const char* nonnull name, int all)
{
        if (strchr(name, '/')) {
                struct stat st;
                if (access(name, X_OK) == 0 && stat(name, &st) == 0 &&
                    !S_ISDIR(st.st_mode)) {
                        puts(name);
                        return 1;
                }
                return 0;
        }
        const char* nullable path = var_get_str(sh->scope, "PATH");
        if (!path)
                path = SH_DEFAULT_PATH;
        int n = 0;
        const char* nonnull cur = path;
        char* nullable cand;
        while ((cand = path_search_next(path, &cur, name))) {
                struct stat st;
                if (access(cand, R_OK) == 0 && stat(cand, &st) == 0 &&
                    !S_ISDIR(st.st_mode)) {
                        puts(cand);
                        n++;
                        if (!all) {
                                free(cand);
                                break;
                        }
                }
                free(cand);
        }
        return n;
}

/* ================= umask / ulimit / times ================= */

static void umask_print_symbolic(mode_t m)
{
        const char who[] = "ugo";
        for (int c = 0; c < 3; c++) {
                mode_t p = (~m >> (3 * (2 - c))) & 7;
                if (c)
                        putchar(',');
                printf("%c=", who[c]);
                if (p & 4)
                        putchar('r');
                if (p & 2)
                        putchar('w');
                if (p & 1)
                        putchar('x');
        }
        putchar('\n');
}

/* copy one class of a mode across all classes (bash's copyuser & co) */
static mode_t umask_copyuser(mode_t m)
{
        return ((m & 0400) ? 0444 : 0) | ((m & 0200) ? 0222 : 0) | ((m & 0100) ? 0111 : 0);
}

static mode_t umask_copygroup(mode_t m)
{
        return ((m & 0040) ? 0444 : 0) | ((m & 0020) ? 0222 : 0) | ((m & 0010) ? 0111 : 0);
}

static mode_t umask_copyother(mode_t m)
{
        return ((m & 0004) ? 0444 : 0) | ((m & 0002) ? 0222 : 0) | ((m & 0001) ? 0111 : 0);
}

/* apply a chmod-style symbolic mode to m; (mode_t)-1 on error.
 * Structure follows bash's parse_symbolic_mode (builtins/umask.def): each
 * action adjusts the allowed-permission bits, applied to the running mode,
 * while u/g/o copies and X are resolved against the original mode. */
static mode_t umask_symbolic(mode_t m, const char* nonnull s)
{
        mode_t initial = ~m & 0777;
        mode_t bits = initial;
        for (;;) {
                mode_t who = 0;
                while (*s == 'u' || *s == 'g' || *s == 'o' || *s == 'a') {
                        switch (*s++) {
                        case 'u':
                                who |= 0700;
                                continue;
                        case 'g':
                                who |= 0070;
                                continue;
                        case 'o':
                                who |= 0007;
                                continue;
                        default: /* a */
                                who |= 0777;
                                continue;
                        }
                }
                if (!who)
                        who = 0777;
        start_op:
                mode_t perm = 0;
                char op = *s++;
                if (op != '+' && op != '-' && op != '=')
                        return (mode_t)-1;
                for (;; s++) {
                        switch (*s) {
                        case 'u':
                                perm = umask_copyuser(initial);
                                break;
                        case 'g':
                                perm = umask_copygroup(initial);
                                break;
                        case 'o':
                                perm = umask_copyother(initial);
                                break;
                        case 'r':
                                perm |= 0444;
                                break;
                        case 'w':
                                perm |= 0222;
                                break;
                        case 'X':
                                /* no-op unless the original mode has x */
                                if (!(initial & 0111))
                                        break;
                                /* fallthrough */
                        case 'x':
                                perm |= 0111;
                                break;
                        case 's':
                                perm |= 06000;
                                break;
                        case 't':
                                perm |= 01000;
                                break;
                        default:
                                goto perms_done;
                        }
                }
        perms_done:
                perm &= who;
                switch (op) {
                case '+':
                        bits |= perm;
                        break;
                case '-':
                        bits &= ~perm;
                        break;
                default: /* = */
                        bits = (bits & ~who) | perm;
                        break;
                }
                if (!*s)
                        break;
                if (*s == ',')
                        s++;
                else if (*s == '+' || *s == '-' || *s == '=')
                        goto start_op;
                else
                        return (mode_t)-1;
        }
        return ~bits & 0777;
}

static const struct ulimit_ent* nullable ulimit_find(char c)
{
        for (size_t i = 0; i < sizeof(ulimit_table) / sizeof(ulimit_table[0]); i++)
                if (ulimit_table[i].opt == c)
                        return &ulimit_table[i];
        return NULL;
}

static rlim_t ulimit_value(const struct ulimit_ent* nonnull e, int hard)
{
        if (e->resource < 0) {
                long r = pathconf(".", _PC_PIPE_BUF);
                return r >= 0 ? (rlim_t)r : 0;
        }
        struct rlimit rl;
        if (getrlimit(e->resource, &rl) < 0)
                return RLIM_INFINITY;
        return hard ? rl.rlim_max : rl.rlim_cur;
}

static void ulimit_print_val(rlim_t v, rlim_t factor)
{
        if (v == RLIM_INFINITY)
                printf("unlimited\n");
        else
                printf("%llu\n", (unsigned long long)(v / factor));
}

static void print_timeval(struct timeval tv)
{
        printf("%ldm%.3fs", (long)tv.tv_sec / 60,
               (double)(tv.tv_sec % 60) + (double)tv.tv_usec / 1e6);
}

/* ================= mapfile ================= */

/* evaluate `callback INDEX 'LINE'` like bash's mapfile -C */
static void mapfile_callback(shell* nonnull sh, const char* nonnull cb, size_t idx, const char* nonnull line)
{
        strbuf b;
        sb_init(&b);
        sb_printf(&b, "%s %zu '", cb, idx);
        for (const char* nonnull p = line; *p; p++) {
                if (*p == '\'')
                        sb_puts(&b, "'\\''");
                else
                        sb_putc(&b, *p);
        }
        sb_putc(&b, '\'');
        char* nonnull text = sb_finish(&b);
        sh_run_string_input(sh, text);
        free(text);
}

/* ================= directories ================= */

static char* nonnull dirs_entry(shell* nonnull sh, const char* nonnull path, int long_form)
{
        if (!long_form) {
                const char* nullable home = var_get_str(sh->scope, "HOME");
                size_t hl = home ? strlen(home) : 0;
                if (hl && !strncmp(path, home, hl) &&
                    (path[hl] == '/' || path[hl] == 0)) {
                        strbuf b;
                        sb_init(&b);
                        sb_puts(&b, "~");
                        sb_puts(&b, path + hl);
                        return sb_finish(&b);
                }
        }
        return xstrdup(path);
}

/* current directory followed by the saved stack, top first */
static void dirs_list(shell* nonnull sh, strvec* nonnull out)
{
        sv_init(out);
        /* the logical path, like bash ($PWD), not the physical getcwd() */
        const char* nullable pwd = var_get_str(sh->scope, "PWD");
        if (pwd && *pwd) {
                sv_push(out, xstrdup(pwd));
        } else {
                char* nullable cw = getcwd(NULL, 0);
                sv_push(out, cw ? cw : xstrdup("?"));
        }
        for (size_t i = sh->dirstack.len; i-- > 0;)
                sv_push(out, xstrdup(sh->dirstack.v[i]));
}

/* keep the DIRSTACK array in sync with the directory list */
static void dirs_sync(shell* nonnull sh)
{
        strvec l;
        dirs_list(sh, &l);
        var* nonnull v = var_set(sh->scope, "DIRSTACK");
        if (v->attrs & V_ARRAY) {
                var_array_clear(v);
        } else {
                free(v->value);
                v->value = NULL;
        }
        v->attrs |= V_ARRAY;
        for (size_t i = 0; i < l.len; i++)
                var_array_set(v, i, l.v[i]);
        sv_free(&l);
}

static void dirs_print(shell* nonnull sh, int mode, int long_form)
{
        /* mode: 0 list, 1 -p, 2 -v */
        strvec l;
        dirs_list(sh, &l);
        for (size_t i = 0; i < l.len; i++) {
                char* nonnull e = dirs_entry(sh, l.v[i], long_form);
                if (mode == 2)
                        printf("%2zu  %s\n", i, e);
                else if (mode == 1)
                        puts(e);
                else {
                        fputs(i ? " " : "", stdout);
                        fputs(e, stdout);
                }
                free(e);
        }
        if (mode == 0)
                putchar('\n');
        sv_free(&l);
        dirs_sync(sh);
}

/* replace the stack with the tail of L (L[0] is the current dir) */
static void dirs_set_stack(shell* nonnull sh, strvec* nonnull l)
{
        for (size_t i = 0; i < sh->dirstack.len; i++)
                free(sh->dirstack.v[i]);
        sh->dirstack.len = 0;
        for (size_t i = l->len; i-- > 1;)
                sv_push(&sh->dirstack, xstrdup(l->v[i]));
}

static int dirs_apply(shell* nonnull sh, strvec* nonnull l, int do_cd)
{
        if (do_cd) {
                char* nullable args[2] = {(char*)"pushd", l->v[0]};
                if (bi_cd(sh, 2, args) != 0)
                        return 1;
        }
        dirs_set_stack(sh, l);
        return 0;
}

static void rotate_left(strvec* nonnull l, size_t n)
{
        for (size_t k = 0; k < n % l->len; k++) {
                char* nullable t = l->v[0];
                memmove(l->v, l->v + 1, (l->len - 1) * sizeof(char*));
                l->v[l->len - 1] = t;
        }
}

static int is_disabled(const shell* nonnull sh, const char* nonnull name)
{
        for (size_t i = 0; i < sh->cmds.disabled.len; i++)
                if (!strcmp(sh->cmds.disabled.v[i], name))
                        return 1;
        return 0;
}

static void set_disabled(shell* nonnull sh, const char* nonnull name, int off)
{
        for (size_t i = 0; i < sh->cmds.disabled.len; i++) {
                if (!strcmp(sh->cmds.disabled.v[i], name)) {
                        if (!off) {
                                free(sh->cmds.disabled.v[i]);
                                sh->cmds.disabled.v[i] = sh->cmds.disabled.v[--sh->cmds.disabled.len];
                        }
                        return;
                }
        }
        if (off)
                sv_push(&sh->cmds.disabled, xstrdup(name));
}

/* ================= trivial ================= */

int bi_colon(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        (void)sh;
        (void)argc;
        (void)argv;
        return 0;
}

int bi_true(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        (void)sh;
        (void)argc;
        (void)argv;
        return 0;
}

int bi_false(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        (void)sh;
        (void)argc;
        (void)argv;
        return 1;
}

int bi_echo(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int newline = 1, escapes = sh->shopts.xpg_echo;
        int i = 1;
        /* in posix mode xpg_echo skips option processing (bash) */
        while (!(sh->opts.posix && sh->shopts.xpg_echo) &&
               i < argc && argv[i][0] == '-' && argv[i][1]) {
                int ok = 1;
                for (char* nonnull q = argv[i] + 1; *q; q++)
                        if (*q != 'n' && *q != 'e' && *q != 'E') {
                                ok = 0;
                                break;
                        }
                if (!ok)
                        break;
                for (char* nonnull q = argv[i] + 1; *q; q++) {
                        if (*q == 'n')
                                newline = 0;
                        else if (*q == 'e')
                                escapes = 1;
                        else
                                escapes = 0;
                }
                i++;
        }
        int stop = 0;
        for (int k = i; k < argc && !stop; k++) {
                if (k > i)
                        putchar(' ');
                if (escapes)
                        stop = echo_escapes(argv[k]);
                else
                        fputs(argv[k], stdout);
        }
        if (newline && !stop)
                putchar('\n');
        if (fflush(stdout) != 0 || ferror(stdout)) {
                warnx_("echo: write error: %s", strerror(errno));
                clearerr(stdout);
                return 1;
        }
        return 0;
}

int bi_cd(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        if (sh->opts.restricted) {
                warnx_("cd: restricted");
                return 1;
        }
        const char* nonnull me = (argc > 0 && argv[0]) ? argv[0] : "cd";
        int physical = -1; /* default: set -P */
        int print = 0;
        int i = 1;
        for (; i < argc; i++) {
                if (argv[i][0] != '-' || !argv[i][1])
                        break;
                if (!strcmp(argv[i], "--")) {
                        i++;
                        break;
                }
                for (char* nonnull q = argv[i] + 1; *q; q++) {
                        if (*q == 'P')
                                physical = 1;
                        else if (*q == 'L')
                                physical = 0;
                        else if (*q != 'e' && *q != '@') {
                                warnx_("%s: -%c: invalid option", me, *q);
                                warnx_("%s: usage: cd [-L|[-P [-e]]] [-@] [dir]", me);
                                return 2;
                        }
                }
        }
        if (i < argc && !argv[i][0]) {
                warnx_("%s: null directory", me);
                return 1;
        }
        if (argc - i > 1) {
                warnx_("%s: too many arguments", me);
                return 2;
        }
        const char* nullable dir = i < argc ? argv[i] : var_get_str(sh->scope, "HOME");
        if (!dir) {
                warnx_("%s: HOME not set", me);
                return 1;
        }
        if (!strcmp(dir, "-")) {
                dir = var_get_str(sh->scope, "OLDPWD");
                if (!dir) {
                        warnx_("%s: OLDPWD not set", me);
                        return 1;
                }
                print = 1;
        }
        if (physical < 0)
                physical = sh->opts.physical; /* set -P */
        /* logical current dir (bash -L default), from the tracked path.
         * It stays valid when the directory was removed (bash keeps OLDPWD) */
        const char* nullable pwdv = sh->logical_pwd;
        char* nullable oldpwd = NULL;
        if (pwdv && pwdv[0] == '/')
                oldpwd = xstrdup(pwdv);
        else
                oldpwd = getcwd(NULL, 0);
        char* nullable target = NULL;
        int no_cdpath = dir[0] == '/' || !strcmp(dir, "-") || !strcmp(dir, ".") ||
                        !strcmp(dir, "..") || !strncmp(dir, "./", 2) || !strncmp(dir, "../", 3);
        if (!no_cdpath) {
                const char* nullable cdpath = var_get_str(sh->scope, "CDPATH");
                if (cdpath && *cdpath) {
                        const char* nonnull cp = cdpath;
                        for (;;) {
                                const char* nullable colon = strchr(cp, ':');
                                size_t len = colon ? (size_t)(colon - cp) : strlen(cp);
                                char* nonnull d = xstrndup(cp, len);
                                /* tilde expansion in CDPATH entries */
                                char* nullable exp = NULL;
                                if (d[0] == '~' && (d[1] == 0 || d[1] == '/')) {
                                        const char* nullable home = var_get_str(sh->scope, "HOME");
                                        if (home) {
                                                strbuf hb;
                                                sb_init(&hb);
                                                sb_puts(&hb, home);
                                                sb_puts(&hb, d + 1);
                                                exp = sb_finish(&hb);
                                        }
                                }
                                const char* nonnull base = exp ? exp : d;
                                strbuf b;
                                sb_init(&b);
                                if (*base) {
                                        sb_puts(&b, base);
                                        sb_putc(&b, '/');
                                        sb_puts(&b, dir);
                                } else {
                                        sb_puts(&b, dir); /* empty element = current dir */
                                }
                                if (access(b.s, X_OK) == 0) {
                                        target = sb_finish(&b);
                                        if (d[0])
                                                print = 1;
                                        free(d);
                                        free(exp);
                                        break;
                                }
                                sb_free(&b);
                                free(d);
                                free(exp);
                                if (!colon)
                                        break;
                                cp = colon + 1;
                        }
                }
        }
        if (!target)
                target = xstrdup(dir);
        /* -L chdirs to the lexical path, so /bin/../usr/bin works even
         * when /bin is a symlink (bash) */
        char* nullable logical = NULL;
        if (!physical) {
                strbuf b;
                sb_init(&b);
                if (target[0] == '/') {
                        sb_puts(&b, target);
                } else {
                        sb_puts(&b, oldpwd ? oldpwd : "/");
                        sb_putc(&b, '/');
                        sb_puts(&b, target);
                }
                char* nonnull abs = sb_finish(&b);
                /* bash canonicalizes only an existing path (canonpath
                 * PATH_CHECKEXISTS): `cd x/..' fails when x does not exist */
                logical = canon_logical_exists(abs);
                free(abs);
        }
        int crc = chdir(physical ? target : (logical ? logical : target));
        if (crc < 0 && sh->shopts.cdable_vars && !strchr(dir, '/')) {
                /* cdable_vars: the operand names a variable holding DIR */
                const char* nullable dv = var_get_str(sh->scope, dir);
                if (dv && *dv) {
                        strbuf b;
                        sb_init(&b);
                        if (dv[0] == '/') {
                                sb_puts(&b, dv);
                        } else {
                                sb_puts(&b, oldpwd ? oldpwd : "/");
                                sb_putc(&b, '/');
                                sb_puts(&b, dv);
                        }
                        char* nonnull abs = sb_finish(&b);
                        char* nonnull nl = physical ? xstrdup(abs) : canon_logical(abs);
                        free(abs);
                        if (chdir(nl) == 0) {
                                puts(dv); /* bash echoes the value */
                                free(target);
                                target = xstrdup(dv);
                                free(logical);
                                logical = nl;
                                crc = 0;
                        } else {
                                free(nl);
                        }
                }
        }
        if (crc < 0) {
                warnx_("%s: %s: %s", me, target, strerror(errno));
                free(logical);
                free(target);
                free(oldpwd);
                return 1;
        }
        char* nullable newpwd = (physical || !logical) ? getcwd(NULL, 0) : logical;
        if (!newpwd)
                newpwd = xstrdup(target);
        int st = 0;
        if (oldpwd) {
                var* nullable ov = var_find(sh->scope, "OLDPWD");
                if (ov && (ov->attrs & V_READONLY)) {
                        warnx_("OLDPWD: readonly variable");
                        st = 1;
                } else {
                        set_var_value(sh, "OLDPWD", oldpwd);
                        var* nullable v = var_find(sh->scope, "OLDPWD");
                        if (v)
                                v->attrs |= V_EXPORT;
                }
        }
        var* nullable v = var_find(sh->scope, "PWD");
        if (v && (v->attrs & V_READONLY)) {
                warnx_("PWD: readonly variable");
                st = 1;
        } else {
                set_var_value(sh, "PWD", newpwd);
                v = var_find(sh->scope, "PWD");
                if (v)
                        v->attrs |= V_EXPORT;
        }
        if (print)
                puts(newpwd);
        free(sh->logical_pwd);
        sh->logical_pwd = xstrdup(newpwd);
        free(newpwd);
        free(oldpwd);
        free(target);
        sh_dirstack_sync(sh);
        return st;
}

int bi_pwd(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int physical = 0;
        for (int i = 1; i < argc; i++) {
                if (argv[i][0] != '-' || !argv[i][1])
                        break;
                if (!strcmp(argv[i], "--"))
                        break;
                for (char* nonnull q = argv[i] + 1; *q; q++) {
                        if (*q == 'P')
                                physical = 1;
                        else if (*q == 'L')
                                physical = 0;
                        else {
                                warnx_("pwd: -%c: invalid option", *q);
                                warnx_("pwd: usage: pwd [-LP]");
                                return 2;
                        }
                }
        }
        if (!physical) {
                /* the internally tracked logical path, not $PWD: tampering
                 * with the variable does not affect pwd -L (bash). It is
                 * printed even when the directory no longer exists. */
                const char* nullable pwd = sh->logical_pwd;
                if (pwd && pwd[0] == '/')
                        return pwd_write(pwd);
        }
        char* nullable p = getcwd(NULL, 0);
        if (!p) {
                warnx_("pwd: %s", strerror(errno));
                return 1;
        }
        int st = pwd_write(p);
        if (physical && sh->opts.posix) {
                /* POSIX: -P updates PWD */
                set_var_value(sh, "PWD", p);
                var* nullable v = var_find(sh->scope, "PWD");
                if (v)
                        v->attrs |= V_EXPORT;
        }
        free(p);
        return st;
}

/* ================= flow control ================= */

int bi_exit(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        /* a bare exit in the EXIT trap keeps the triggering status */
        int code = sh->ts.in_exit_trap ? sh->ts.exit_trap_status : sh->lc.status;
        int idx = 1;
        if (idx < argc && !strcmp(argv[idx], "--"))
                idx++;
        if (idx < argc) {
                const char* nonnull a = argv[idx];
                char* nullable end = NULL;
                errno = 0;
                long long v = strtoll(a, &end, 10);
                if (!*a || (end && *end) || errno == ERANGE) {
                        warnx_("exit: %s: numeric argument required", a);
                        return 2;
                }
                if (idx + 1 < argc) {
                        /* bash 5.3: report usage error without exiting */
                        warnx_("exit: too many arguments");
                        return 2;
                }
                code = (int)(v & 0xff);
        }
        sh_throw(sh, EXN_EXIT, code, 0);
        return 0;
}

int bi_return(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        if (sh->cf.func_depth == 0 && sh->cf.source_depth == 0 && sh->nest.funsub == 0) {
                warnx_("return: can only `return' from a function or sourced script");
                return 2;
        }
        int code = sh->lc.status;
        int idx = 1;
        if (idx < argc && !strcmp(argv[idx], "--"))
                idx++;
        if (idx < argc) {
                const char* nonnull a = argv[idx];
                char* nullable end = NULL;
                errno = 0;
                long long v = strtoll(a, &end, 10);
                if (!*a || (end && *end) || errno == ERANGE) {
                        warnx_("return: %s: numeric argument required", a);
                        code = 2;
                } else if (idx + 1 < argc) {
                        warnx_("return: too many arguments");
                        code = 2;
                } else {
                        code = (int)(v & 0xff);
                }
        }
        sh_throw(sh, EXN_RETURN, code, 0);
        return 0;
}

int bi_break(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int code;
        int n = loop_count(sh, argc, argv, "break", &code);
        if (sh->nest.loop == 0) {
                warnx_("break: only meaningful in a `for', `while', or `until' loop");
                return 0;
        }
        sh_throw(sh, EXN_BREAK, code, code ? sh->nest.loop : n);
        return 0;
}

int bi_continue(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int code;
        int n = loop_count(sh, argc, argv, "continue", &code);
        if (sh->nest.loop == 0) {
                warnx_("continue: only meaningful in a `for', `while', or `until' loop");
                return 0;
        }
        if (code) {
                /* loop count out of range: bash breaks all loops */
                sh_throw(sh, EXN_BREAK, 1, sh->nest.loop);
                return 0;
        }
        sh_throw(sh, EXN_CONTINUE, 0, n);
        return 0;
}

int bi_shift(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int idx = 1;
        if (idx < argc && !strcmp(argv[idx], "--"))
                idx++;
        long n = 1;
        if (idx < argc) {
                const char* nonnull a = argv[idx];
                char* nullable end = NULL;
                errno = 0;
                long v = strtol(a, &end, 10);
                if (!*a || (end && *end) || errno == ERANGE) {
                        warnx_("shift: %s: numeric argument required", a);
                        return 2;
                }
                if (idx + 1 < argc) {
                        warnx_("shift: too many arguments");
                        return 2;
                }
                if (v < 0) {
                        warnx_("shift: %s: shift count out of range", a);
                        return 1;
                }
                n = v;
        }
        if (n > sh->cf.argc) {
                if (sh->shopts.shift_verbose)
                        warnx_("shift: %d: shift count out of range", (int)n);
                return 1;
        }
        if (n > 0)
                sh->cf.argv += n;
        sh->cf.argc -= (int)n;
        return 0;
}

/* enabled set -o options, alphabetical (for $SHELLOPTS) */
void setopt_all(shell* nonnull sh, strvec* nonnull out)
{
        for (int i = 0; option_names[i]; i++)
                if (setopt_on(sh, option_names[i]))
                        sv_push(out, xstrdup(option_names[i]));
}

int shell_option_on(shell* nonnull sh, const char* nonnull name)
{
        return setopt_on(sh, name);
}

int bi_set(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        if (argc == 1) {
                /* print all variables sorted by name (bash) */
                strvec seen;
                sv_init(&seen);
                var* nullable* nullable vars = NULL;
                size_t nv = 0;
                for (var_scope* nullable s = sh->scope; s; s = s->parent) {
                        if (s->temporary)
                                continue;
                        for (size_t i = 0; i < s->nbuckets; i++) {
                                for (var* nullable v = s->buckets[i]; v; v = v->next) {
                                        int dup = 0;
                                        for (size_t k = 0; k < seen.len; k++)
                                                if (!strcmp(seen.v[k], v->name)) {
                                                        dup = 1;
                                                        break;
                                                }
                                        if (dup)
                                                continue;
                                        sv_push(&seen, xstrdup(v->name));
                                        vars = xrealloc(vars, (nv + 1) * sizeof(*vars));
                                        vars[nv++] = v;
                                }
                        }
                }
                if (nv > 1)
                        sh_qsort(vars, nv, sizeof(*vars), set_cmp_var);
                for (size_t i = 0; i < nv; i++) {
                        sh_sync_special_var(sh, vars[i]);
                        set_print_var(vars[i]);
                }
                free(vars);
                sv_free(&seen);
                /* functions come after the variables, sorted by name (bash) */
                strvec fnames;
                sv_init(&fnames);
                for (func_entry* nullable f = sh->cmds.functions; f; f = f->next)
                        sv_push(&fnames, xstrdup(f->name));
                sh_qsort(fnames.v, fnames.len, sizeof(char*), str_ptr_cmp);
                for (size_t k = 0; k < fnames.len; k++) {
                        func_entry* nullable f = sh_find_function(sh, fnames.v[k]);
                        if (f)
                                sh_print_func_def(f);
                }
                sv_free(&fnames);
                return 0;
        }
        int i = 1;
        for (; i < argc; i++) {
                char* nonnull a = argv[i];
                if (!strcmp(a, "--")) {
                        set_positional(sh, argc - i - 1, argv + i + 1);
                        return 0;
                }
                if (!strcmp(a, "-")) {
                        sh->opts.xtrace = 0;
                        sh->opts.verbose = 0;
                        /* `set -' alone keeps the positional parameters */
                        if (i + 1 < argc)
                                set_positional(sh, argc - i - 1, argv + i + 1);
                        return 0;
                }
                if (a[0] != '-' && a[0] != '+')
                        break;
                int sign = a[0] == '-';
                if (!strcmp(a, "-o") || !strcmp(a, "+o")) {
                        if (i + 1 < argc) {
                                i++;
                                if (!set_named_option(sh, argv[i], sign))
                                        return 2;
                        } else {
                                print_options(sh, !sign);
                        }
                        continue;
                }
                for (char* nonnull q = a + 1; *q; q++) {
                        switch (*q) {
                        case 'e':
                                sh->opts.errexit = sign;
                                break;
                        case 'u':
                                sh->opts.nounset = sign;
                                break;
                        case 'x':
                                sh->opts.xtrace = sign;
                                break;
                        case 'v':
                                sh->opts.verbose = sign;
                                break;
                        case 'f':
                                sh->opts.noglob = sign;
                                break;
                        case 'n':
                                sh->opts.noexec = sign;
                                break;
                        case 'a':
                                sh->opts.allexport = sign;
                                break;
                        case 'm':
                                sh->opts.monitor = sign;
                                sh->sess.job_control = sign;
                                break;
                        case 'b':
                                sh->opts.notify = sign;
                                break;
                        case 'C':
                                sh->opts.noclobber = sign;
                                break;
                        case 'P':
                                sh->opts.physical = sign;
                                break;
                        case 'E':
                                sh->opts.errtrace = sign;
                                break;
                        case 'T':
                                sh->opts.functrace = sign;
                                break;
                        case 'h':
                                sh->opts.hashall = sign;
                                break;
                        case 'B':
                                sh->opts.braceexpand = sign;
                                break;
                        case 'r':
                                if (!sign) {
                                        warnx_("set: +r: invalid option");
                                        return 1;
                                }
                                sh->opts.restricted = 1;
                                break;
                        case 'H':
                                (void)set_named_option(sh, "histexpand", sign);
                                break;
                        case 'i':
                                break;
                        case 'k':
                                sh->opts.keyword = sign;
                                break;
                        case 'p':
                                (void)set_named_option(sh, "privileged", sign);
                                break;
                        case 't':
                                sh->opts.onecmd = sign;
                                break;
                        case 'o':
                                if (i + 1 < argc) {
                                        i++;
                                        if (!set_named_option(sh, argv[i], sign))
                                                return 2;
                                } else {
                                        print_options(sh, !sign);
                                }
                                break;
                        default:
                                warnx_("set: -%c: invalid option", *q);
                                return 2;
                        }
                }
        }
        if (i < argc)
                set_positional(sh, argc - i, argv + i);
        return 0;
}

int shell_shopt_on(const shell* nonnull sh, const char* nonnull name)
{
        for (size_t i = 0; i < sizeof(shopt_defs) / sizeof(shopt_defs[0]); i++)
                if (!strcmp(shopt_defs[i].name, name))
                        return *(const int*)((const char*)&sh->shopts + shopt_defs[i].offset);
        for (const extra_opt* nullable e = sh->extra_opts; e; e = e->next)
                if (e->kind == 0 && !strcmp(e->name, name))
                        return e->on;
        return 0;
}

int bi_shopt(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int action = 0; /* 0 list, 1 set, 2 unset */
        int quiet = 0, printable = 0, set_o_mode = 0;
        int s_seen = 0, u_seen = 0;
        int i = 1;
        for (; i < argc; i++) {
                if (argv[i][0] != '-' || !argv[i][1])
                        break;
                if (!strcmp(argv[i], "--")) {
                        i++;
                        break;
                }
                for (char* nonnull q = argv[i] + 1; *q; q++) {
                        switch (*q) {
                        case 's':
                                action = 1;
                                s_seen = 1;
                                break;
                        case 'u':
                                action = 2;
                                u_seen = 1;
                                break;
                        case 'q':
                                quiet = 1;
                                break;
                        case 'p':
                                printable = 1;
                                break;
                        case 'o':
                                set_o_mode = 1;
                                break;
                        default:
                                warnx_("shopt: -%c: invalid option", *q);
                                return 2;
                        }
                }
        }
        if (s_seen && u_seen) {
                warnx_("shopt: cannot set and unset shell options simultaneously");
                return 1;
        }
        if (i >= argc) {
                if (set_o_mode) {
                        if (!quiet)
                                print_options(sh, printable);
                        return 0;
                }
                /* merged listing of real and state-only options, sorted */
                strvec names;
                sv_init(&names);
                for (size_t k = 0; k < sizeof(shopt_defs) / sizeof(shopt_defs[0]); k++)
                        sv_push(&names, xstrdup(shopt_defs[k].name));
                for (extra_opt* nullable e = sh->extra_opts; e; e = e->next)
                        if (e->kind == 0)
                                sv_push(&names, xstrdup(e->name));
                sh_qsort(names.v, names.len, sizeof(char*), str_ptr_cmp);
                for (size_t k = 0; k < names.len; k++) {
                        int* nullable p = shopt_ptr(sh, names.v[k]);
                        if (!p)
                                p = extra_opt_ptr(sh, names.v[k], 0);
                        if (!p)
                                continue;
                        if (action == 1 && !*p)
                                continue;
                        if (action == 2 && *p)
                                continue;
                        if (quiet)
                                continue;
                        if (printable)
                                printf("shopt -%s %s\n", *p ? "s" : "u", names.v[k]);
                        else
                                printf("%-20s\t%s\n", names.v[k], *p ? "on" : "off");
                }
                sv_free(&names);
                return 0;
        }
        int status = 0;
        for (; i < argc; i++) {
                int* nullable p = set_o_mode ? set_option_ptr(sh, argv[i]) : shopt_ptr(sh, argv[i]);
                if (!p && !set_o_mode)
                        p = extra_opt_ptr(sh, argv[i], 0); /* never invent options */
                if (!p) {
                        warnx_("shopt: %s: invalid %soption name", argv[i],
                               set_o_mode ? "" : "shell ");
                        if (!set_o_mode) /* bash quirk: -o errors keep status 0 */
                                status = 1;
                        continue;
                }
                if (action == 1) {
                        *p = 1;
                        if (p == &sh->shopts.extdebug && !sh->cf.args_seeded)
                                sh_args_init(sh); /* bash seeds the main frame */
                } else if (action == 2) {
                        *p = 0;
                } else if (quiet) {
                        if (!*p)
                                status = 1;
                } else {
                        if (set_o_mode && printable)
                                printf("set %s %s\n", *p ? "-o" : "+o", argv[i]);
                        else if (printable)
                                printf("shopt -%s %s\n", *p ? "s" : "u", argv[i]);
                        else
                                printf("%-20s\t%s\n", argv[i], *p ? "on" : "off");
                        /* query returns failure if the option is off (bash) */
                        if (!*p)
                                status = 1;
                }
        }
        return status;
}

int bi_trap(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        if (argc == 1) {
                trap_list_all(sh, 0);
                return 0;
        }
        int argi = 1;
        int dashdash = 0;
        if (!strcmp(argv[argi], "--")) {
                argi++; /* end of options */
                dashdash = 1;
        }
        if (!dashdash && argi < argc && argv[argi][0] == '-' && argv[argi][1] &&
            strcmp(argv[argi], "-l") && strcmp(argv[argi], "-p") &&
            strcmp(argv[argi], "-P") && strcmp(argv[argi], "-")) {
                warnx_("trap: %s: invalid option", argv[argi]);
                return 2;
        }
        if (argi < argc && !strcmp(argv[argi], "-l")) {
                print_signal_table();
                return 0;
        }
        if (argi < argc && (!strcmp(argv[argi], "-p") || !strcmp(argv[argi], "-P"))) {
                int raw = !strcmp(argv[argi], "-P");
                if (argi + 1 >= argc) {
                        trap_list_all(sh, raw);
                        return 0;
                }
                for (int i = argi + 1; i < argc; i++) {
                        int sig = parse_trap_signal(argv[i]);
                        if (sig == -999) {
                                warnx_("trap: %s: invalid signal specification", argv[i]);
                                return 1;
                        }
                        /* -p/-P show inherited traps even if reset in a subshell */
                        const char* nullable act = trap_lookup_any(sh, sig);
                        if (!act || !strcmp(act, "-"))
                                continue;
                        if (raw) {
                                puts(act);
                        } else {
                                char* nonnull q = sh_quote_single(act);
                                printf("trap -- %s %s\n", q, trap_sig_name(sig));
                                free(q);
                        }
                }
                return 0;
        }
        if (argi >= argc) {
                warnx_("trap: usage: trap [-lp] [[arg] signal_spec ...]");
                return 2;
        }
        /* bash's operand rules (builtins/trap.def):
         *  - a first operand that is all digits and a valid signal: every
         *    operand is a signal to reset
         *  - a single signal-name operand: reset it
         *  - otherwise it is the action, and the rest are signals */
        const char* nonnull first = argv[argi];
        int first_sig = -999;
        if (*first && strspn(first, "0123456789") == strlen(first))
                first_sig = parse_trap_signal(first);
        int revert = 0;
        int start;
        const char* nullable action = NULL;
        if (first_sig != -999) {
                revert = 1;
                start = argi;
        } else if (argc - argi == 1 && parse_trap_signal(first) != -999) {
                revert = 1;
                start = argi;
        } else {
                action = first;
                start = argi + 1;
                if (start >= argc) {
                        warnx_("trap: usage: trap [-lp] [[arg] signal_spec ...]");
                        return 2;
                }
                if (!*action)
                        action = ""; /* ignore */
                else if (!strcmp(action, "-"))
                        revert = 1; /* remove the trap */
        }
        for (int i = start; i < argc; i++) {
                int sig = parse_trap_signal(argv[i]);
                if (sig == -999) {
                        warnx_("trap: %s: invalid signal specification", argv[i]);
                        return 1;
                }
                sh_set_trap(sh, sig, revert ? NULL : action);
        }
        return 0;
}

void sh_jobs_notify(shell* nonnull sh)
{
        if (!sh->opts.notify)
                return;
        sh_job_poll(sh);
        int changed = 0;
        for (job* nullable j = sh->js.jobs; j; j = j->next) {
                if (!j->changed || (!j->done && !j->stopped))
                        continue;
                job_print(sh, j, JF_STD, stderr);
                j->changed = 0;
                changed = 1;
        }
        if (changed)
                fflush(stderr);
        jobs_remove_done(sh);
}

int bi_jobs(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int form = JF_STD, state = 0, exec_x = 0;
        int i = 1;
        for (; i < argc; i++) {
                char* nonnull a = argv[i];
                if (a[0] != '-' || !a[1])
                        break;
                if (!strcmp(a, "--")) {
                        i++;
                        break;
                }
                for (char* nonnull q = a + 1; *q; q++) {
                        switch (*q) {
                        case 'l':
                                form = JF_LONG;
                                break;
                        case 'p':
                                form = JF_PID;
                                break;
                        case 'n':
                                form = JF_CHANGED;
                                break;
                        case 'r':
                                state = 1;
                                break;
                        case 's':
                                state = 2;
                                break;
                        case 'x':
                                if (form != JF_STD) {
                                        warnx_("jobs: no other options allowed with `-x'");
                                        return 1;
                                }
                                exec_x = 1;
                                break;
                        default:
                                warnx_("jobs: -%c: invalid option", *q);
                                fputs("jobs: usage: jobs [-lnprs] [jobspec ...] or jobs -x command [args]\n", stderr);
                                return 2;
                        }
                }
        }
        if (exec_x) {
                char* nullable* nonnull av = xmalloc((size_t)(argc - i + 1) * sizeof(*av));
                int n = 0;
                for (; i < argc; i++) {
                        char* nonnull a = argv[i];
                        if (a[0] == '%') {
                                job* nullable j = sh_job_by_spec(sh, a);
                                if (j) {
                                        char* nonnull s = xmalloc(32);
                                        snprintf(s, 32, "%d", (int)j->pgid);
                                        av[n++] = s;
                                        continue;
                                }
                        }
                        av[n++] = xstrdup(a);
                }
                if (n == 0) {
                        free(av);
                        fputs("jobs: usage: jobs [-lnprs] [jobspec ...] or jobs -x command [args]\n", stderr);
                        return 2;
                }
                int st = sh_run_argv(sh, n, av, 0);
                for (int k = 0; k < n; k++)
                        free(av[k]);
                free(av);
                return st;
        }
        sh_job_poll(sh);
        int status = 0;
        if (i < argc) {
                for (; i < argc; i++) {
                        job* nullable j = sh_job_by_spec(sh, argv[i]);
                        if (!j) {
                                warnx_("jobs: %s: no such job", argv[i]);
                                status = 1;
                                continue;
                        }
                        if (form == JF_CHANGED && !j->changed)
                                continue;
                        job_print(sh, j, form == JF_CHANGED ? JF_STD : form, stdout);
                        j->changed = 0;
                        if (j->done) {
                                sh_coproc_reap(sh, j);
                                sh_job_remove(sh, j);
                        }
                }
                return status;
        }
        int total = 0;
        for (job* nullable j = sh->js.jobs; j; j = j->next)
                total++;
        job* nullable* nullable list = total ? xmalloc((size_t)total * sizeof(*list)) : NULL;
        int k = 0;
        for (job* nullable j = sh->js.jobs; j; j = j->next)
                list[k++] = j;
        for (int idx = total - 1; idx >= 0; idx--) {
                job* nonnull j = list[idx];
                if (state == 1 && !(!j->done && !j->stopped))
                        continue;
                if (state == 2 && !j->stopped)
                        continue;
                if (form == JF_CHANGED && !j->changed)
                        continue;
                job_print(sh, j, form == JF_CHANGED ? JF_STD : form, stdout);
                j->changed = 0;
        }
        free(list);
        if (state == 0)
                jobs_remove_done(sh);
        return 0;
}

/* bash remembers a bounded window of already-reaped child statuses */
int sh_reaped_lookup(const shell* nonnull sh, pid_t pid, int* nonnull st)
{
        int cap = sh->js.reaped_cap;
        if (!sh->js.reaped || cap <= 0)
                return 0;
        for (int i = 0; i < sh->js.nreaped; i++) {
                int idx = (sh->js.reaped_head + i) % cap;
                if (sh->js.reaped[idx].pid == pid) {
                        *st = sh->js.reaped[idx].status;
                        return 1;
                }
        }
        return 0;
}

void sh_reaped_add(shell* nonnull sh, pid_t pid, int st)
{
        int cap = sh->js.reaped_cap;
        if (!sh->js.reaped || cap <= 0) {
                cap = SH_REAPED_CAP;
                sh->js.reaped = xcalloc((size_t)cap, sizeof(*sh->js.reaped));
                sh->js.reaped_cap = cap;
                sh->js.reaped_head = 0;
                sh->js.nreaped = 0;
        }
        for (int i = 0; i < sh->js.nreaped; i++) {
                int idx = (sh->js.reaped_head + i) % cap;
                if (sh->js.reaped[idx].pid == pid) {
                        sh->js.reaped[idx].status = st;
                        return;
                }
        }
        int idx;
        if (sh->js.nreaped < cap) {
                idx = (sh->js.reaped_head + sh->js.nreaped) % cap;
                sh->js.nreaped++;
        } else {
                idx = sh->js.reaped_head;
                sh->js.reaped_head = (sh->js.reaped_head + 1) % cap;
        }
        sh->js.reaped[idx].pid = pid;
        sh->js.reaped[idx].status = st;
}

int bi_wait(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int status = 0;
        int opt_n = 0;
        const char* nullable pvar = NULL;
        int i = 1;
        for (; i < argc; i++) {
                char* nonnull a = argv[i];
                if (a[0] != '-' || !a[1])
                        break;
                if (!strcmp(a, "--")) {
                        i++;
                        break;
                }
                for (char* nonnull q = a + 1; *q; q++) {
                        if (*q == 'n') {
                                opt_n = 1;
                        } else if (*q == 'f') {
                                /* force: no-op without job control */
                        } else if (*q == 'p') {
                                if (i + 1 >= argc) {
                                        warnx_("wait: -p: option requires an argument");
                                        return 2;
                                }
                                pvar = argv[++i];
                        } else {
                                warnx_("wait: -%c: invalid option", *q);
                                return 2;
                        }
                }
        }
        sh_reap_pending(sh);
        if (opt_n) {
                int nt = argc - i;
                wait_target* nullable ts = nt > 0 ? xcalloc((size_t)nt, sizeof(*ts)) : NULL;
                int n = 0;
                for (int k = i; k < argc; k++) {
                        if (argv[k][0] == '%') {
                                job* nullable j = sh_job_by_spec(sh, argv[k]);
                                if (!j) {
                                        warnx_("wait: %s: no such job", argv[k]);
                                        free(ts);
                                        return 127;
                                }
                                ts[n].is_job = 1;
                                ts[n].job_id = j->id;
                                n++;
                        } else {
                                pid_t pid = 0;
                                if (!wait_pid_arg(argv[k], &pid) || pid <= 0) {
                                        warnx_("wait: `%s': not a pid or valid job spec", argv[k]);
                                        free(ts);
                                        return 127;
                                }
                                job* nullable j = job_by_pid(sh, pid);
                                if (j) {
                                        ts[n].is_job = 1;
                                        ts[n].job_id = j->id;
                                } else {
                                        ts[n].is_job = 0;
                                        ts[n].pid = pid;
                                }
                                n++;
                        }
                }
                for (;;) {
                        sh_reap_pending(sh);
                        if (wait_n_done(sh, ts, n, pvar, &status)) {
                                free(ts);
                                return status;
                        }
                        if (!wait_n_runnable(sh, ts, n)) {
                                free(ts);
                                return 127;
                        }
                        pid_t pid = 0;
                        int st = 0;
                        int tsig = 0;
                        int r = sh_wait_any_child(sh, 1, &pid, &st, &tsig);
                        if (r == -2) {
                                free(ts);
                                return 128 + tsig;
                        }
                        if (r == 0) {
                                free(ts);
                                return 127;
                        }
                }
        }
        if (i >= argc) {
                job* nullable j = sh->js.jobs;
                while (j) {
                        job* nullable next = j->next;
                        wait_warn_stopped(j);
                        if (!j->done && !j->stopped) {
                                for (int k = 0; k < j->npids; k++) {
                                        if (j->pdone[k])
                                                continue;
                                        int st = 0;
                                        int tsig = 0;
                                        int r = sh_wait_pid(sh, j->pids[k], &st, 1, &tsig);
                                        if (r == -2)
                                                return 128 + tsig;
                                        if (r != 1 || j->stopped)
                                                break;
                                }
                        }
                        if (j->done) {
                                sh_coproc_reap(sh, j);
                                sh_job_remove(sh, j);
                        }
                        j = next;
                }
                sh->js.nreaped = 0;
                sh->js.reaped_head = 0;
                return 0; /* bash: wait without arguments returns 0 */
        }
        for (; i < argc; i++) {
                pid_t pid = 0;
                if (argv[i][0] == '%') {
                        job* nullable j = sh_job_by_spec(sh, argv[i]);
                        if (!j) {
                                warnx_("wait: %s: no such job", argv[i]);
                                status = 127;
                                continue;
                        }
                        int tsig = 0;
                        status = wait_job_all(sh, j, &tsig);
                        if (tsig)
                                return status;
                        if (j->npids > 0 && wait_bind_pid(sh, pvar, j->pids[j->npids - 1]))
                                status = 1;
                        if (j->done) {
                                sh_coproc_reap(sh, j);
                                sh_job_remove(sh, j);
                        }
                        continue;
                } else if (!wait_pid_arg(argv[i], &pid)) {
                        warnx_("wait: `%s': not a pid or valid job spec", argv[i]);
                        status = 1; /* bash: plain wait reports 1 here */
                        continue;
                }
                if (pid <= 0) {
                        warnx_("wait: pid %d is not a child of this shell", (int)pid);
                        status = 127;
                        continue;
                }
                job* nullable dj = job_by_pid(sh, pid);
                if (dj) {
                        int tsig = 0;
                        status = wait_job_all(sh, dj, &tsig);
                        if (tsig)
                                return status;
                        if (wait_bind_pid(sh, pvar, pid))
                                status = 1;
                        if (dj->done) {
                                sh_coproc_reap(sh, dj);
                                sh_job_remove(sh, dj);
                        }
                        continue;
                }
                int st = 0;
                if (sh_reaped_lookup(sh, pid, &st)) {
                        /* bash repeats the status of an already-waited pid */
                        status = wait_bind_pid(sh, pvar, pid) ? 1 : wait_status_code(st);
                        continue;
                }
                int tsig = 0;
                int r = sh_wait_pid(sh, pid, &st, 1, &tsig);
                if (r == -2)
                        return 128 + tsig;
                if (r != 1) {
                        if (errno == ECHILD)
                                warnx_("wait: pid %d is not a child of this shell", (int)pid);
                        else
                                warnx_("wait: %d: %s", (int)pid, strerror(errno));
                        status = 127;
                        continue;
                }
                status = wait_bind_pid(sh, pvar, pid) ? 1 : wait_status_code(st);
                job* nullable done = job_by_pid(sh, pid);
                if (done && done->done) {
                        sh_coproc_reap(sh, done);
                        sh_job_remove(sh, done);
                }
        }
        return status;
}

int bi_kill(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int sig = SIGTERM;
        int i = 1;
        if (i < argc && (!strcmp(argv[i], "-l") || !strcmp(argv[i], "-L"))) {
                i++;
                if (i >= argc) {
                        if (!sh->opts.posix) {
                                print_signal_table();
                        } else {
                                int first = 1;
                                for (int k = 1; k < 65; k++) {
                                        char nbuf[32];
                                        const char* nullable nm = signal_display_name(k, nbuf, sizeof(nbuf));
                                        if (!nm)
                                                continue;
                                        fputs(first ? "" : " ", stdout);
                                        fputs(nm, stdout);
                                        first = 0;
                                }
                                putchar(10);
                        }
                        return 0;
                }
                int status = 0;
                for (; i < argc; i++) {
                        const char* nonnull a = argv[i];
                        intmax_t n = 0;
                        if (sh_parse_int(a, 10, 0, 255, &n)) {
                                if (n == 0) {
                                        printf("EXIT\n");
                                        continue;
                                }
                                if (n > 128)
                                        n -= 128; /* exit status 128+N */
                                char nbuf[32];
                                const char* nullable nm = (n > 0 && n < 128)
                                                              ? signal_display_name((int)n, nbuf, sizeof(nbuf))
                                                              : NULL;
                                if (!nm) {
                                        warnx_("kill: %s: invalid signal specification", a);
                                        status = 1;
                                } else {
                                        puts(nm);
                                }
                        } else {
                                int sn = parse_trap_signal(a);
                                if (sn == -999) {
                                        warnx_("kill: %s: invalid signal specification", a);
                                        status = 1;
                                } else {
                                        printf("%d\n", sn);
                                }
                        }
                }
                return status;
        }
        int sig_done = 0;
        for (; i < argc; i++) {
                char* nonnull a = argv[i];
                if (!strcmp(a, "--")) {
                        i++;
                        break;
                }
                if (a[0] != '-' || !a[1])
                        break;
                if (sig_done)
                        break; /* a negative pid, not another signal */
                if (a[0] == '-' && a[1] == '-') {
                        warnx_("kill: usage: kill [-s sigspec | -n signum | -sigspec] pid | jobspec ... or kill -l [sigspec]");
                        return 2;
                }
                if (!strcmp(a, "-s") || !strcmp(a, "-n")) {
                        if (i + 1 >= argc) {
                                warnx_("kill: %s: option requires an argument", a);
                                return 2;
                        }
                        int s = parse_trap_signal(argv[++i]);
                        if (s == -999) {
                                warnx_("kill: %s: invalid signal specification", argv[i]);
                                return 1;
                        }
                        sig = s;
                        sig_done = 1;
                        continue;
                }
                const char* nonnull sp = a + 1;
                if ((sp[0] == 's' || sp[0] == 'n') && sp[1])
                        sp++; /* attached -sSIG / -nNUM */
                int s = parse_trap_signal(sp);
                if (s == -999) {
                        warnx_("kill: %s: invalid signal specification", a);
                        return 1;
                }
                sig = s;
                sig_done = 1;
        }
        if (i >= argc) {
                warnx_("kill: usage: kill [-s sigspec | -n signum | -sigspec] pid | jobspec ... or kill -l [sigspec]");
                return 2;
        }
        int status = 0, killed = 0;
        for (; i < argc; i++) {
                pid_t pid;
                if (argv[i][0] == '%') {
                        job* nullable j = sh_job_by_spec(sh, argv[i]);
                        if (!j) {
                                warnx_("kill: %s: no such job", argv[i]);
                                status = 1;
                                continue;
                        }
                        int ok = 1;
                        if (j->job_control && j->pgid > 0) {
                                ok = kill(-j->pgid, sig) == 0;
                        } else {
                                int sent = 0;
                                ok = 0;
                                for (int k = 0; k < j->npids; k++) {
                                        if (j->pdone[k])
                                                continue;
                                        sent = 1;
                                        if (kill(j->pids[k], sig) == 0)
                                                ok = 1;
                                }
                                if (!sent)
                                        ok = 0;
                        }
                        if (!ok) {
                                warnx_("kill: (%d): %s", (int)j->pid, strerror(errno));
                                status = 1;
                        } else {
                                killed = 1;
                        }
                        continue;
                } else {
                        char* nullable end = NULL;
                        errno = 0;
                        long pv = strtol(argv[i], &end, 10);
                        if (!argv[i][0] || (end && *end) || errno == ERANGE) {
                                warnx_("kill: `%s': not a pid or valid job spec", argv[i]);
                                status = 1;
                                continue;
                        }
                        pid = (pid_t)pv;
                        if ((long)pid != pv) {
                                warnx_("kill: `%s': not a pid or valid job spec", argv[i]);
                                status = 1;
                                continue;
                        }
                }
                if (kill(pid, sig) < 0) {
                        warnx_("kill: (%d): %s", (int)pid, strerror(errno));
                        status = 1;
                } else {
                        killed = 1;
                }
        }
        return killed ? 0 : status;
}

/* ================= getopts ================= */

getopts_state sh_getopts_save(const shell* nonnull sh)
{
        return sh->getopts;
}

void sh_getopts_restore(shell* nonnull sh, getopts_state gs)
{
        sh->getopts = gs;
}

int bi_getopts(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int base = 1;
        if (base < argc && !strcmp(argv[base], "--"))
                base++; /* end of the builtin's own options */
        if (base < argc && argv[base][0] == '-' && argv[base][1]) {
                warnx_("getopts: %s: invalid option", argv[base]);
                fputs("getopts: usage: getopts optstring name [arg ...]\n", stderr);
                return 2;
        }
        if (argc - base < 2) {
                /* usage only: no file/line prefix (bash) */
                fputs("getopts: usage: getopts optstring name [arg ...]\n", stderr);
                return 2;
        }
        const char* nonnull optstring = argv[base];
        const char* nonnull name = argv[base + 1];
        int ok = name[0] == '_' || isalpha((unsigned char)name[0]);
        for (const char* nonnull s = name + 1; ok && *s; s++)
                if (!(*s == '_' || isalnum((unsigned char)*s)))
                        ok = 0;
        /* OPTERR controls the diagnostics (default on) */
        int opterr = 1;
        const char* nullable oev = var_get_str(sh->scope, "OPTERR");
        if (oev && *oev) {
                intmax_t ov = 0;
                opterr = sh_parse_int(oev, 10, INT_MIN, INT_MAX, &ov) ? ov != 0 : 0;
        }
        int nargs;
        char* nullable* nullable args;
        if (argc > base + 2) {
                nargs = argc - base - 2;
                args = argv + base + 2;
        } else {
                nargs = sh->cf.argc;
                args = sh->cf.argv;
        }
        var* nullable vind = var_find(sh->scope, "OPTIND");
        int optind = 1;
        if (vind && vind->value) {
                intmax_t ov = 0;
                if (sh_parse_int(vind->value, 10, INT_MIN, INT_MAX, &ov))
                        optind = (int)ov;
        }
        if (optind <= 0)
                optind = 1;
        /* bash clamps OPTIND to the argument count */
        if (optind > nargs + 1)
                optind = nargs + 1;
        /* a different OPTIND binding (e.g. local OPTIND in a recursive
         * function) or an OPTIND assignment restarts parsing; otherwise
         * continue from the internal index (readonly OPTIND stays stale) */
        if (sh->getopts.ind_last > 0 && !sh->getopts.assigned &&
            vind == sh->getopts.ind_var) {
                optind = sh->getopts.ind_last;
                if (optind > nargs + 1)
                        optind = nargs + 1;
        } else {
                sh->getopts.pos = 1;
                sh->getopts.ind_last = optind;
                sh->getopts.ind_var = vind;
                sh->getopts.assigned = 0;
        }
        int ret = 1;
        char optchar = '?';
        char* nullable optarg = NULL;

        const char* nullable arg = (optind - 1 < nargs) ? args[optind - 1] : NULL;
        if (arg && arg[0] == '-' && arg[1]) {
                if (!arg[1] || (arg[1] == '-' && !arg[2])) {
                        optind++;
                        ret = 1;
                } else {
                        if (sh->getopts.pos < 1 ||
                            (size_t)sh->getopts.pos >= strlen(arg)) {
                                optind++;
                                sh->getopts.pos = 1;
                                return bi_getopts(sh, argc, argv);
                        }
                        char c = arg[sh->getopts.pos];
                        if (!c) {
                                optind++;
                                sh->getopts.pos = 1;
                                return bi_getopts(sh, argc, argv);
                        }
                        const char* nullable found = strchr(optstring, c);
                        if (!found || c == ':') {
                                if (optstring[0] != ':' && opterr)
                                        fprintf(stderr, "%s: illegal option -- %c\n", sh->cf.argv0 ? sh->cf.argv0 : argv[0], c);
                                optchar = '?';
                                if (optstring[0] == ':') {
                                        optarg = xmalloc(2);
                                        optarg[0] = c;
                                        optarg[1] = 0;
                                }
                                sh->getopts.pos++;
                                if (!arg[sh->getopts.pos]) {
                                        optind++;
                                        sh->getopts.pos = 1;
                                }
                                ret = 0;
                        } else if (found[1] == ':') {
                                optchar = c;
                                if (arg[sh->getopts.pos + 1]) {
                                        optarg = xstrdup(arg + sh->getopts.pos + 1);
                                        optind++;
                                        sh->getopts.pos = 1;
                                } else {
                                        optind++;
                                        if (optind - 1 < nargs) {
                                                optarg = xstrdup(args[optind - 1]);
                                                optind++;
                                        } else {
                                                if (optstring[0] != ':' && opterr) {
                                                        fprintf(stderr, "%s: option requires an argument -- %c\n", sh->cf.argv0 ? sh->cf.argv0 : argv[0], c);
                                                } else if (optstring[0] == ':') {
                                                        char tmp[2] = {c, 0};
                                                        optarg = xstrdup(tmp);
                                                }
                                                optchar = optstring[0] == ':' ? ':' : '?';
                                        }
                                        sh->getopts.pos = 1;
                                }
                                ret = 0;
                        } else {
                                optchar = c;
                                sh->getopts.pos++;
                                if (!arg[sh->getopts.pos]) {
                                        optind++;
                                        sh->getopts.pos = 1;
                                }
                                ret = 0;
                        }
                }
        }

        char buf[16];
        snprintf(buf, sizeof(buf), "%d", optind);
        var* nullable indv = var_find(sh->scope, "OPTIND");
        if (indv && (indv->attrs & V_READONLY)) {
                warnx_("OPTIND: readonly variable");
        } else {
                set_var_value(sh, "OPTIND", buf);
        }
        /* keep the state in sync so the next call continues */
        sh->getopts.ind_last = optind;
        sh->getopts.ind_var = var_find(sh->scope, "OPTIND");
        var* nullable ov = var_find(sh->scope, "OPTARG");
        if (ov && (ov->attrs & V_READONLY)) {
                warnx_("OPTARG: readonly variable");
        } else if (optarg) {
                set_var_value(sh, "OPTARG", optarg);
        } else if (ov) {
                /* bash unsets OPTARG rather than setting it empty */
                free(ov->value);
                ov->value = NULL;
        }
        free(optarg);
        if (!ok) {
                /* OPTIND/OPTARG are updated even then (bash) */
                warnx_("getopts: `%s': not a valid identifier", name);
                return 1;
        }
        var* nullable nv = var_find(sh->scope, name);
        if (nv && (nv->attrs & V_READONLY)) {
                warnx_("%s: readonly variable", name);
                return ret ? ret : 2; /* at EOF bash keeps the EOF status */
        }
        if (sh_var_noassign(sh, name))
                return 2;
        nv = var_set(sh->scope, name);
        free(nv->value);
        nv->value = xmalloc(2);
        nv->value[0] = optchar;
        nv->value[1] = 0;
        if (nv->name[0] == 'L')
                sh_locale_var_changed(sh, nv->name);
        return ret;
}

/* the parser's read-only view of the alias table */
const char* nullable sh_alias_lookup(const char* nonnull name)
{
        return alias_value(name);
}

int bi_command(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int mode = 0; /* 1 = -v, 2 = -V (last one wins) */
        int p_mode = 0;
        int i = 1;
        for (; i < argc; i++) {
                if (argv[i][0] != '-' || !argv[i][1])
                        break;
                if (!strcmp(argv[i], "--")) {
                        i++;
                        break;
                }
                for (char* nonnull q = argv[i] + 1; *q; q++) {
                        if (*q == 'v')
                                mode = 1;
                        else if (*q == 'V')
                                mode = 2;
                        else if (*q == 'p') {
                                if (sh->opts.restricted) {
                                        warnx_("command: -p: restricted");
                                        return 1;
                                }
                                p_mode = 1;
                        } else {
                                warnx_("command: -%c: invalid option", *q);
                                return 2;
                        }
                }
        }
        /* -p: use the standard utility PATH */
        char dbuf[256];
        size_t dl = 0;
#ifdef _CS_PATH
        dl = confstr(_CS_PATH, dbuf, sizeof(dbuf));
#endif
        char* nullable save_path = NULL;
        if (p_mode) {
                var* nullable pv = var_find(sh->scope, "PATH");
                if (pv && pv->value)
                        save_path = xstrdup(pv->value);
                set_var_value(sh, "PATH", dl ? dbuf : "/bin:/usr/bin");
        }
        int status = 0;
        if (mode) {
                int found_any = 0;
                for (; i < argc; i++) {
                        char* nullable path = NULL;
                        const char* nullable kind = command_desc(sh, argv[i], &path);
                        if (!kind) {
                                if (mode == 2)
                                        warnx_("%s: not found", argv[i]);
                                if (mode == 2)
                                        status = 1;
                                free(path);
                                continue;
                        }
                        found_any = 1;
                        if (mode == 1) {
                                if (!strcmp(kind, "file") || !strcmp(kind, "hashed"))
                                        puts(path);
                                else if (!strcmp(kind, "alias")) {
                                        char* nonnull q = sh_quote_single(alias_value(argv[i]));
                                        printf("alias %s=%s\n", argv[i], q);
                                        free(q);
                                }
                                else
                                        puts(argv[i]);
                        } else if (!strcmp(kind, "function")) {
                                printf("%s is a function\n", argv[i]);
                                func_entry* nullable fe = sh_find_function(sh, argv[i]);
                                if (fe)
                                        sh_print_func_def(fe);
                        } else if (!strcmp(kind, "alias")) {
                                printf("%s is aliased to `%s'\n", argv[i], alias_value(argv[i]));
                        } else if (!strcmp(kind, "keyword")) {
                                printf("%s is a shell keyword\n", argv[i]);
                        } else if (!strcmp(kind, "builtin")) {
                                printf("%s is a shell builtin\n", argv[i]);
                        } else if (!strcmp(kind, "hashed")) {
                                printf("%s is hashed (%s)\n", argv[i], path);
                        } else {
                                printf("%s is %s\n", argv[i], path);
                        }
                        free(path);
                }
                if (mode == 1)
                        status = found_any ? 0 : 1;
        } else if (i < argc) {
                status = sh_run_argv(sh, argc - i, argv + i, 1);
        }
        if (p_mode) {
                if (save_path) {
                        set_var_value(sh, "PATH", save_path);
                        free(save_path);
                } else {
                        var* nullable pv = var_find(sh->scope, "PATH");
                        if (pv) {
                                free(pv->value);
                                pv->value = NULL;
                        }
                }
        }
        return status;
}

int bi_builtin(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int i = 1;
        if (i < argc && !strcmp(argv[i], "--"))
                i++;
        if (i >= argc)
                return 0; /* no-op (bash) */
        if (argv[i][0] == '-' && argv[i][1]) {
                warnx_("builtin: %s: invalid option", argv[i]);
                warnx_("builtin: usage: builtin [shell-builtin [arg ...]]");
                return 2;
        }
        return sh_run_builtin_argv(sh, argc - i, argv + i);
}

int bi_type(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int t_mode = 0, p_mode = 0, P_mode = 0, all = 0;
        int i = 1;
        for (; i < argc; i++) {
                if (argv[i][0] != '-' || !argv[i][1])
                        break;
                if (!strcmp(argv[i], "--")) {
                        i++;
                        break;
                }
                for (char* nonnull q = argv[i] + 1; *q; q++) {
                        switch (*q) {
                        case 't':
                                t_mode = 1;
                                break;
                        case 'p':
                                p_mode = 1;
                                break;
                        case 'P':
                                P_mode = 1;
                                break;
                        case 'a':
                                all = 1;
                                break;
                        case 'f':
                                break; /* accepted, no readline */
                        default:
                                warnx_("type: -%c: invalid option", *q);
                                return 2;
                        }
                }
        }
        int status = 0;
        for (; i < argc; i++) {
                if (p_mode || P_mode) {
                        /* -P always searches PATH; -p does the same but skips
                         * names that resolve to builtins/functions/aliases */
                        if (P_mode) {
                                if (!print_path_matches(sh, argv[i], all))
                                        status = 1;
                        } else {
                                char* nullable path = NULL;
                                const char* nullable kind = command_desc(sh, argv[i], &path);
                                free(path);
                                int search = !kind || !strcmp(kind, "file") ||
                                             !strcmp(kind, "hashed");
                                if (search) {
                                        if (!print_path_matches(sh, argv[i], all))
                                                status = 1;
                                } else if (all) {
                                        print_path_matches(sh, argv[i], 1);
                                }
                        }
                        continue;
                }
                if (all) {
                        if (type_print_all(sh, argv[i], t_mode) == 0)
                                status = 1;
                        continue;
                }
                char* nullable path = NULL;
                const char* nullable kind = command_desc(sh, argv[i], &path);
                if (!kind) {
                        if (!t_mode)
                                warnx_("type: %s: not found", argv[i]);
                        status = 1;
                        continue;
                }
                if (t_mode) {
                        puts(strcmp(kind, "hashed") ? kind : "file");
                } else {
                        if (!strcmp(kind, "function")) {
                                printf("%s is a function\n", argv[i]);
                                func_entry* nullable fe = sh_find_function(sh, argv[i]);
                                if (fe)
                                        sh_print_func_def(fe);
                        } else if (!strcmp(kind, "hashed")) {
                                printf("%s is hashed (%s)\n", argv[i], path);
                        } else if (!strcmp(kind, "alias"))
                                printf("%s is aliased to `%s'\n", argv[i], alias_value(argv[i]));
                        else if (!strcmp(kind, "keyword"))
                                printf("%s is a shell keyword\n", argv[i]);
                        else if (!strcmp(kind, "builtin"))
                                printf("%s is a shell builtin\n", argv[i]);
                        else
                                printf("%s is %s\n", argv[i], path);
                }
                free(path);
        }
        return status;
}

int bi_hash(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int l_mode = 0, t_mode = 0, d_mode = 0, p_mode = 0, r_mode = 0;
        int i = 1;
        for (; i < argc; i++) {
                if (argv[i][0] != '-' || !argv[i][1])
                        break;
                if (!strcmp(argv[i], "--")) {
                        i++;
                        break;
                }
                for (char* nonnull q = argv[i] + 1; *q; q++) {
                        switch (*q) {
                        case 'l':
                                l_mode = 1;
                                break;
                        case 't':
                                t_mode = 1;
                                break;
                        case 'd':
                                d_mode = 1;
                                break;
                        case 'p':
                                p_mode = 1;
                                break;
                        case 'r':
                                r_mode = 1;
                                break;
                        default:
                                warnx_("hash: -%c: invalid option", *q);
                                return 2;
                        }
                }
        }
        if (!sh->opts.hashall && !r_mode && !p_mode && !d_mode) {
                warnx_("hash: hashing disabled");
                return 1;
        }
        if (r_mode) {
                sh_hash_clear(sh);
                if (i >= argc)
                        return 0;
        }
        if (p_mode) {
                if (argc - i < 2) {
                        warnx_("hash: -p: option requires a pathname and a name");
                        return 2;
                }
                if (sh->opts.restricted && strchr(argv[i], '/')) {
                        warnx_("hash: %s: restricted", argv[i]);
                        return 1;
                }
                sh_hash_insert(sh, argv[i + 1], argv[i]);
                return 0;
        }
        if (t_mode) {
                int status = 0;
                for (; i < argc; i++) {
                        const char* nullable p = sh_hash_get(sh, argv[i], 0);
                        if (p) {
                                puts(p);
                        } else {
                                warnx_("hash: %s: not found", argv[i]);
                                status = 1;
                        }
                }
                return status;
        }
        if (d_mode) {
                int status = 0;
                for (; i < argc; i++)
                        if (sh_hash_remove(sh, argv[i])) {
                                warnx_("hash: %s: not found", argv[i]);
                                status = 1;
                        }
                return status;
        }
        if (i < argc && !l_mode) {
                /* hash the named commands; pathnames are silently ignored */
                int status = 0;
                for (; i < argc; i++) {
                        if (strchr(argv[i], '/'))
                                continue;
                        if (sh_hash_path(sh, argv[i])) {
                                warnx_("hash: %s: not found", argv[i]);
                                status = 1;
                        }
                }
                return status;
        }
        hashed_cmd* nullable h = sh_hash_list(sh);
        if (!h) {
                if (!l_mode)
                        printf("hash: hash table empty\n");
                return 0;
        }
        if (l_mode) {
                for (hashed_cmd* nullable q = h; q; q = q->next) {
                        const char* nonnull hp = q->path;
                        const char* nonnull hn = q->name;
                        int needp = 0, needn = 0;
                        for (const char* nonnull z = hp; *z && !needp; z++)
                                needp = !((*z >= 'a' && *z <= 'z') || (*z >= 'A' && *z <= 'Z') ||
                                          (*z >= '0' && *z <= '9') ||
                                          strchr("_@%+=:,./-", *z));
                        for (const char* nonnull z = hn; *z && !needn; z++)
                                needn = !((*z >= 'a' && *z <= 'z') || (*z >= 'A' && *z <= 'Z') ||
                                          (*z >= '0' && *z <= '9') ||
                                          strchr("_@%+=:,./-", *z));
                        char* nonnull qp = needp ? sh_quote_single(hp) : xstrdup(hp);
                        char* nonnull qn = needn ? sh_quote_single(hn) : xstrdup(hn);
                        printf("builtin hash -p %s %s\n", qp, qn);
                        free(qp);
                        free(qn);
                }
                return 0;
        }
        printf("hits\tcommand\n");
        for (hashed_cmd* nullable q = h; q; q = q->next)
                printf("%4u\t%s\n", q->hits, q->path);
        return 0;
}

/* ================= let ================= */

int bi_let(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int st = 1;
        for (int i = 1; i < argc; i++) {
                int err = 0;
                intmax_t v = arith_eval_expanded(sh, argv[i], &err);
                if (err) {
                        if (err != 4) /* 4: already reported (readonly) */
                                warnx_("let: %s: arithmetic syntax error", argv[i]);
                        if (err == 6) /* array subscript error aborts this command */
                                sh_throw(sh, EXN_ARITH, 1, 0);
                        return 1;
                }
                st = v == 0;
        }
        return st;
}

/* ================= alias ================= */

int bi_alias(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        (void)sh;
        int argi = 1;
        if (argi < argc && (!strcmp(argv[argi], "--") || !strcmp(argv[argi], "-p")))
                argi++;
        if (argi >= argc) {
                for (alias_entry* nullable a = g_aliases; a; a = a->next) {
                        char* nonnull q = sh_quote_single(a->value);
                        printf("alias %s=%s\n", a->name, q);
                        free(q);
                }
                return 0;
        }
        int status = 0;
        for (int i = argi; i < argc; i++) {
                char* nullable eq = strchr(argv[i], '=');
                if (!eq) {
                        alias_entry* nullable a;
                        for (a = g_aliases; a; a = a->next)
                                if (!strcmp(a->name, argv[i]))
                                        break;
                        if (a) {
                                char* nonnull q = sh_quote_single(a->value);
                                printf("alias %s=%s\n", a->name, q);
                                free(q);
                        } else {
                                warnx_("alias: %s: not found", argv[i]);
                                status = 1;
                        }
                        continue;
                }
                char* nonnull name = xstrndup(argv[i], (size_t)(eq - argv[i]));
                alias_entry* nullable a;
                for (a = g_aliases; a; a = a->next)
                        if (!strcmp(a->name, name))
                                break;
                if (!a) {
                        a = xcalloc(1, sizeof(*a));
                        a->name = name;
                        a->next = g_aliases;
                        g_aliases = a;
                } else {
                        free(name);
                }
                free(a->value);
                a->value = xstrdup(eq + 1);
        }
        return status;
}

int bi_unalias(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        (void)sh;
        int argi = 1;
        if (argi < argc && !strcmp(argv[argi], "--"))
                argi++;
        if (argi < argc && !strcmp(argv[argi], "-a")) {
                while (g_aliases) {
                        alias_entry* nullable n = g_aliases->next;
                        free(g_aliases->name);
                        free(g_aliases->value);
                        free(g_aliases);
                        g_aliases = n;
                }
                return 0;
        }
        if (argi >= argc) {
                warnx_("unalias: usage: unalias [-a] name [name ...]");
                return 2;
        }
        int status = 0;
        for (int i = argi; i < argc; i++) {
                alias_entry* nullable* nonnull pp = &g_aliases;
                int found = 0;
                while (*pp) {
                        if (!strcmp((*pp)->name, argv[i])) {
                                alias_entry* nonnull d = *pp;
                                *pp = d->next;
                                free(d->name);
                                free(d->value);
                                free(d);
                                found = 1;
                                break;
                        }
                        pp = &(*pp)->next;
                }
                if (!found) {
                        warnx_("unalias: %s: not found", argv[i]);
                        status = 1;
                }
        }
        return status;
}

int bi_umask(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        (void)sh;
        int symbolic = 0, printp = 0;
        int i = 1;
        for (; i < argc; i++) {
                const char* nonnull a = argv[i];
                if (a[0] != '-' || !a[1])
                        break; /* "-" is an operand */
                if (!strcmp(a, "--")) {
                        i++;
                        break;
                }
                for (const char* nonnull p = a + 1; *p; p++) {
                        if (*p == 'S')
                                symbolic = 1;
                        else if (*p == 'p')
                                printp = 1;
                        else {
                                warnx_("umask: -%c: invalid option", *p);
                                return 2;
                        }
                }
        }
        mode_t cur = umask(0);
        umask(cur);
        if (i >= argc) {
                if (symbolic) {
                        if (printp)
                                fputs("umask -S ", stdout);
                        umask_print_symbolic(cur);
                } else if (printp) {
                        printf("umask %04o\n", (unsigned)cur);
                } else {
                        printf("%04o\n", (unsigned)cur);
                }
                return 0;
        }
        const char* nonnull m = argv[i];
        mode_t nm;
        if (isdigit((unsigned char)m[0])) {
                char* nullable end = NULL;
                unsigned long v = strtoul(m, &end, 8);
                if (!*m || (end && *end) || v > 07777) {
                        warnx_("umask: %s: octal number out of range", m);
                        return 1;
                }
                nm = (mode_t)v;
        } else {
                nm = umask_symbolic(cur, m);
                if (nm == (mode_t)-1) {
                        warnx_("umask: %s: invalid symbolic mode", m);
                        return 1;
                }
        }
        umask(nm);
        if (symbolic)
                umask_print_symbolic(nm);
        return 0;
}

int bi_ulimit(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        (void)sh;
        int hard = 0, soft = 0, all = 0;
        const struct ulimit_ent* nonnull sel = ulimit_find('f');
        int argi = 1;
        for (; argi < argc; argi++) {
                char* nonnull a = argv[argi];
                if (a[0] != '-')
                        break;
                for (char* nonnull q = a + 1; *q; q++) {
                        if (*q == 'H') {
                                hard = 1;
                                continue;
                        }
                        if (*q == 'S') {
                                soft = 1;
                                continue;
                        }
                        if (*q == 'a') {
                                all = 1;
                                continue;
                        }
                        const struct ulimit_ent* nullable e = ulimit_find(*q);
                        if (!e) {
                                warnx_("ulimit: -%c: invalid option", *q);
                                return 2;
                        }
                        sel = e;
                }
        }
        int setting = argi < argc;
        if (!hard && !soft) {
                if (setting)
                        hard = soft = 1;
                else
                        soft = 1;
        }
        if (all) {
                for (size_t i = 0; i < sizeof(ulimit_table) / sizeof(ulimit_table[0]); i++) {
                        const struct ulimit_ent* nonnull e = &ulimit_table[i];
                        char unitbuf[48];
                        if (e->units)
                                snprintf(unitbuf, sizeof(unitbuf), "(%s, -%c) ",
                                         e->units, e->opt);
                        else
                                snprintf(unitbuf, sizeof(unitbuf), "(-%c) ", e->opt);
                        printf("%-20s %20s", e->desc, unitbuf);
                        ulimit_print_val(ulimit_value(e, hard && !soft), e->factor);
                }
                return 0;
        }
        if (sel->resource < 0 && setting) {
                warnx_("ulimit: pipe size: cannot modify limit: %s", strerror(EINVAL));
                return 1;
        }
        if (setting) {
                const char* nonnull a = argv[argi];
                rlim_t val;
                if (!strcmp(a, "unlimited")) {
                        val = RLIM_INFINITY;
                } else {
                        uintmax_t uv = 0;
                        if (!sh_parse_uint(a, 10, UINTMAX_MAX, &uv) ||
                            (sel->factor && uv > (uintmax_t)RLIM_INFINITY / sel->factor)) {
                                warnx_("ulimit: %s: invalid number", a);
                                return 1;
                        }
                        val = (rlim_t)uv * sel->factor;
                }
                struct rlimit rl;
                if (getrlimit(sel->resource, &rl) < 0)
                        return 1;
                /* non-root soft unlimited is clamped to the hard limit (bash) */
                if (val == RLIM_INFINITY && !hard && geteuid() != 0 &&
                    rl.rlim_cur <= rl.rlim_max)
                        val = rl.rlim_max;
                if (soft)
                        rl.rlim_cur = val;
                if (hard)
                        rl.rlim_max = val;
                if (setrlimit(sel->resource, &rl) < 0) {
                        warnx_("ulimit: %s: cannot modify limit: %s", sel->desc,
                               strerror(errno));
                        return 1;
                }
                return 0;
        }
        ulimit_print_val(ulimit_value(sel, hard && !soft), sel->factor);
        return 0;
}

int bi_times(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        (void)sh;
        if (argc > 1 && argv[1][0] == '-' && argv[1][1] &&
            strcmp(argv[1], "--") && strcmp(argv[1], "-")) {
                warnx_("times: %s: invalid option", argv[1]);
                return 2;
        }
        struct rusage self, kids;
        if (getrusage(RUSAGE_SELF, &self) == 0 &&
            getrusage(RUSAGE_CHILDREN, &kids) == 0) {
                print_timeval(self.ru_utime);
                putchar(' ');
                print_timeval(self.ru_stime);
                putchar('\n');
                print_timeval(kids.ru_utime);
                putchar(' ');
                print_timeval(kids.ru_stime);
                putchar('\n');
                return 0;
        }
        struct tms t;
        times(&t);
        printf("%ldm%.3fs %ldm%.3fs\n%ldm%.3fs %ldm%.3fs\n",
               (long)t.tms_utime / 100 / 60, (double)(t.tms_utime / 100 % 60) + (t.tms_utime % 100) / 100.0,
               (long)t.tms_stime / 100 / 60, (double)(t.tms_stime / 100 % 60) + (t.tms_stime % 100) / 100.0,
               (long)t.tms_cutime / 100 / 60, (double)(t.tms_cutime / 100 % 60) + (t.tms_cutime % 100) / 100.0,
               (long)t.tms_cstime / 100 / 60, (double)(t.tms_cstime / 100 % 60) + (t.tms_cstime % 100) / 100.0);
        return 0;
}

int bi_mapfile(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int strip = 0;
        int maxn = -1, skip = 0, origin = 0, origin_set = 0, fd = 0;
        long quantum = 5000, line_count = 0;
        const char* nullable callback = NULL;
        char delim = '\n';
        const char* nullable arrname = NULL;
        int argi = 1;
        for (; argi < argc; argi++) {
                char* nonnull a = argv[argi];
                if (a[0] != '-')
                        break;
                if (!strcmp(a, "--")) {
                        argi++;
                        break;
                }
                /* clustered/attached options, e.g. -tn2 or -n 2 */
                for (char* nonnull q = a + 1; *q; q++) {
                        char opt = *q;
                        if (opt == 't') {
                                strip = 1;
                                continue;
                        }
                        const char* nonnull val;
                        if (q[1]) {
                                val = q + 1;
                                q += strlen(q) - 1;
                        } else if (argi + 1 < argc) {
                                val = argv[++argi];
                        } else {
                                warnx_("mapfile: -%c: option requires an argument", opt);
                                return 2;
                        }
                        switch (opt) {
                        case 'n':
                        case 's': {
                                intmax_t nv = 0;
                                if (!sh_parse_int(val, 10, 0, INT_MAX, &nv)) {
                                        warnx_("mapfile: %s: invalid line count", val);
                                        return 1;
                                }
                                if (opt == 'n')
                                        maxn = (int)nv;
                                else
                                        skip = (int)nv;
                                break;
                        }
                        case 'O': {
                                intmax_t ov = 0;
                                if (!sh_parse_int(val, 10, 0, INT_MAX, &ov)) {
                                        warnx_("mapfile: %s: invalid array origin", val);
                                        return 1;
                                }
                                origin = (int)ov;
                                origin_set = 1;
                                break;
                        }
                        case 'u': {
                                intmax_t uv = 0;
                                if (!sh_parse_int(val, 10, 0, INT_MAX, &uv)) {
                                        warnx_("mapfile: %s: invalid file descriptor specification", val);
                                        return 1;
                                }
                                fd = (int)uv;
                                break;
                        }
                        case 'd':
                                delim = val[0];
                                break;
                        case 'C':
                                callback = val;
                                break;
                        case 'c': {
                                intmax_t qv = 0;
                                if (!sh_parse_int(val, 10, 1, INT_MAX, &qv)) {
                                        warnx_("mapfile: %s: invalid callback quantum", val);
                                        return 1;
                                }
                                quantum = (long)qv;
                                break;
                        }
                        default:
                                warnx_("mapfile: -%c: invalid option", opt);
                                return 2;
                        }
                }
        }
        if (fd < 0 || fcntl(fd, F_GETFD) < 0) {
                warnx_("mapfile: %d: invalid file descriptor: %s", fd, strerror(errno));
                return 1;
        }
        if (argi < argc)
                arrname = argv[argi];
        if (!arrname)
                arrname = "MAPFILE";
        if (!sh_is_valid_name(arrname)) {
                warnx_("mapfile: `%s': not a valid identifier", arrname);
                return 1;
        }
        if (maxn == 0)
                maxn = -1; /* bash: -n 0 copies all lines */
        if (sh_var_noassign(sh, arrname))
                return 1;
        var* nullable v = var_find(sh->scope, arrname);
        if (v && (v->attrs & V_ASSOC)) {
                warnx_("mapfile: %s: not an indexed array", arrname);
                return 1;
        }
        if (v && (v->attrs & V_READONLY)) {
                warnx_("%s: readonly variable", arrname);
                return 1;
        }
        v = var_set(sh->scope, arrname);
        v->attrs |= V_ARRAY;
        v->assigned = 1;
        if (!origin_set) {
                /* bash replaces the array contents only without explicit -O */
                var_array_clear(v);
        }

        int count = 0, skipped = 0;
        strbuf line;
        sb_init(&line);
        for (;;) {
                char c;
                ssize_t r = read(fd, &c, 1);
                if (r < 0 && errno == EINTR)
                        continue;
                if (r <= 0) {
                        if (line.len) {
                                /* a partial line at EOF is stored like a
                                 * complete one, callback included */
                                char* nonnull s = sb_finish(&line);
                                if (skipped >= skip) {
                                        if (callback && (++line_count % quantum) == 0) {
                                                mapfile_callback(sh, callback,
                                                                 (size_t)(origin + count), s);
                                                v = var_set(sh->scope, arrname);
                                                v->attrs |= V_ARRAY;
                                                v->assigned = 1;
                                        }
                                        int app = 0;
                                        char* nonnull cv = sh_convert_value(sh, v, s, &app);
                                        var_array_set(v, (size_t)(origin + count), cv);
                                        free(cv);
                                        count++;
                                }
                                free(s);
                                sb_init(&line);
                        }
                        break;
                }
                if (c == delim) {
                        if (!strip)
                                sb_putc(&line, c); /* bash keeps the delimiter without -t */
                        char* nonnull s = sb_finish(&line);
                        sb_init(&line);
                        if (skipped < skip) {
                                skipped++;
                                free(s);
                                continue;
                        }
                        if (callback && (++line_count % quantum) == 0) {
                                mapfile_callback(sh, callback, (size_t)(origin + count), s);
                                v = var_set(sh->scope, arrname);
                                v->attrs |= V_ARRAY;
                                v->assigned = 1;
                        }
                        int app = 0;
                        char* nonnull cv = sh_convert_value(sh, v, s, &app);
                        var_array_set(v, (size_t)(origin + count), cv);
                        free(cv);
                        count++;
                        free(s);
                        if (maxn >= 0 && count >= maxn)
                                break;
                        continue;
                }
                sb_putc(&line, c);
        }
        sb_free(&line);
        return 0;
}

/* ================= eval / exec / source ================= */

int bi_eval(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int argi = 1;
        if (argi < argc && argv[argi][0] == '-') {
                if (!strcmp(argv[argi], "--"))
                        argi++; /* end of options */
                else if (strcmp(argv[argi], "-")) {
                        warnx_("eval: %s: invalid option", argv[argi]);
                        return 2;
                }
        }
        strbuf b;
        sb_init(&b);
        for (int i = argi; i < argc; i++) {
                if (i > argi)
                        sb_putc(&b, ' ');
                sb_puts(&b, argv[i]);
        }
        char* nonnull text = sb_finish(&b);
        sh->sess.xtrace_level++;
        int st = sh_run_string_input(sh, text);
        sh->sess.xtrace_level--;
        free(text);
        if (st == 2 && sh->ps.last_parse_error_kind == PERR_ARRAY_ASSIGN)
                sh_throw(sh, EXN_ABORT, 1, 0);
        return st;
}

int bi_exec(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        if (sh->opts.restricted) {
                warnx_("exec: restricted");
                return 1;
        }
        int clear_env = 0, login = 0;
        const char* nullable a0 = NULL;
        int i = 1;
        for (; i < argc; i++) {
                if (argv[i][0] != '-' || !argv[i][1])
                        break;
                if (!strcmp(argv[i], "--")) {
                        i++;
                        break;
                }
                for (char* nonnull q = argv[i] + 1; *q; q++) {
                        if (*q == 'c') {
                                clear_env = 1;
                        } else if (*q == 'l') {
                                login = 1;
                        } else if (*q == 'a') {
                                if (i + 1 < argc)
                                        a0 = argv[++i];
                        } else {
                                warnx_("exec: -%c: invalid option", *q);
                                return 2;
                        }
                }
        }
        if (i >= argc) {
                /* redirections only: nothing to replace */
                return 0;
        }
        int n = argc - i;
        /* resolve the program before argv[0] may be renamed */
        const char* nonnull cmdword = argv[i];
        char* nonnull exe;
        if (strchr(cmdword, '/')) {
                exe = xstrdup(cmdword);
        } else {
                char* nullable sp = search_path(sh, cmdword);
                exe = sp ? sp : xstrdup(cmdword);
        }
        char* nullable* nonnull av = xmalloc(((size_t)n + 1) * sizeof(char*));
        for (int k = 0; k < n; k++)
                av[k] = argv[i + k];
        av[n] = NULL;
        char* nullable login0 = NULL;
        if (a0) {
                av[0] = (char*)a0;
        } else if (login) {
                strbuf b;
                sb_init(&b);
                sb_putc(&b, '-');
                sb_puts(&b, av[0]);
                login0 = sb_finish(&b);
                av[0] = login0;
        }
        int st = sh_exec_replace(sh, n, av, clear_env, exe);
        free(login0);
        free(exe);
        free(av);
        /* bash: execfail does not help inside a subshell */
        if (!sh->sess.interactive && (!sh->shopts.execfail || sh->sess.subshell))
                sh_throw(sh, EXN_EXIT, st, 0);
        return st;
}

int bi_source(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        const char* nullable search = NULL; /* -p path */
        int i = 1;
        if (i < argc && !strcmp(argv[i], "--")) {
                i++;
        } else if (i < argc && argv[i][0] == '-' && argv[i][1] == 'p') {
                if (argv[i][2]) {
                        search = argv[i] + 2;
                        i++;
                } else {
                        if (i + 1 >= argc) {
                                warnx_("source: -p: option requires an argument");
                                warnx_("source: usage: source [-p path] filename [arguments]");
                                return 2;
                        }
                        search = argv[i + 1];
                        i += 2;
                }
        }
        if (i >= argc) {
                warnx_("%s: filename argument required", argv[0]);
                warnx_("%s: usage: source [-p path] filename [arguments]", argv[0]);
                return 2;
        }
        const char* nonnull path = argv[i];
        if (sh->opts.restricted && strchr(path, '/')) {
                warnx_("%s: %s: restricted", argv[0], path);
                return 1;
        }
        char* nullable searched = NULL;
        if (search) {
                /* search the filename in the given path */
                const char* nonnull cur = search;
                char* nullable cand;
                while ((cand = path_search_next(search, &cur, path))) {
                        if (access(cand, R_OK) == 0) {
                                searched = cand;
                                break;
                        }
                        free(cand);
                }
                if (searched)
                        path = searched;
        } else if (!strchr(path, '/') && sh->shopts.sourcepath) {
                /* source only needs the file to be readable */
                searched = search_path_mode(sh, path, R_OK);
                if (searched)
                        path = searched;
        }
        struct stat sb;
        if (stat(path, &sb) == 0 && S_ISDIR(sb.st_mode)) {
                warnx_("%s: %s: is a directory", argv[0], path);
                free(searched);
                return 1;
        }
        int st = sh_source(sh, path, argc - i - 1, argv + i + 1);
        free(searched);
        return st;
}

void sh_dirstack_sync(shell* nonnull sh)
{
        dirs_sync(sh);
}

/* DIRSTACK is special: assigning to its elements rewrites the stack
 * (element 0, the current directory, cannot be changed this way) */
void sh_dirstack_from_array(shell* nonnull sh)
{
        var* nullable v = var_find(sh->scope, "DIRSTACK");
        if (!v || !(v->attrs & V_ARRAY))
                return;
        for (size_t i = 0; i < sh->dirstack.len; i++)
                free(sh->dirstack.v[i]);
        sh->dirstack.len = 0;
        strvec tmp;
        sv_init(&tmp);
        var_array_iter it;
        intmax_t ai;
        char* nonnull av;
        var_array_iter_init(&it, v);
        while (var_array_iter_next(&it, &ai, &av))
                if (ai > 0)
                        sv_push(&tmp, xstrdup(av));
        for (size_t i = tmp.len; i-- > 0;)
                sv_push(&sh->dirstack, tmp.v[i]);
        free(tmp.v);
}

int bi_dirs(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int mode = 0, long_form = 0, clear = 0, index = 0, have_index = 0;
        for (int i = 1; i < argc; i++) {
                const char* nonnull a = argv[i];
                if (!strcmp(a, "-p")) {
                        mode = 1;
                } else if (!strcmp(a, "-v")) {
                        mode = 2;
                } else if (!strcmp(a, "-l")) {
                        long_form = 1;
                } else if (!strcmp(a, "-c")) {
                        clear = 1;
                } else if ((a[0] == '+' || a[0] == '-') &&
                           isdigit((unsigned char)a[1])) {
                        intmax_t iv = 0;
                        if (!sh_parse_int(a + 1, 10, 0, INT_MAX, &iv))
                                iv = INT_MAX;
                        index = a[0] == '+' ? (int)iv : -(int)iv;
                        have_index = 1;
                } else {
                        warnx_("dirs: %s: invalid option", a);
                        return 2;
                }
        }
        if (clear) {
                for (size_t i = 0; i < sh->dirstack.len; i++)
                        free(sh->dirstack.v[i]);
                sh->dirstack.len = 0;
                dirs_sync(sh);
                return 0;
        }
        if (have_index) {
                strvec l;
                dirs_list(sh, &l);
                long idx = index < 0 ? (long)l.len - 1 + index : index;
                if (idx < 0 || (size_t)idx >= l.len) {
                        warnx_("dirs: %d: directory stack index out of range", index);
                        sv_free(&l);
                        return 1;
                }
                char* nonnull e = dirs_entry(sh, l.v[idx], long_form);
                puts(e);
                free(e);
                sv_free(&l);
                return 0;
        }
        dirs_print(sh, mode, long_form);
        return 0;
}

int bi_pushd(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int no_cd = 0, have_index = 0, index = 0;
        int i = 1;
        for (; i < argc; i++) {
                const char* nonnull a = argv[i];
                if (!strcmp(a, "-n")) {
                        no_cd = 1;
                } else if (!strcmp(a, "--")) {
                        i++;
                        break;
                } else if ((a[0] == '+' || a[0] == '-') &&
                           isdigit((unsigned char)a[1])) {
                        intmax_t iv = 0;
                        if (!sh_parse_int(a + 1, 10, 0, INT_MAX, &iv))
                                iv = INT_MAX;
                        have_index = 1;
                        index = a[0] == '+' ? (int)iv : -(int)iv;
                } else {
                        break;
                }
        }
        if (argc - i > 1) {
                warnx_("pushd: too many arguments");
                return 1;
        }
        if (have_index) {
                strvec l;
                dirs_list(sh, &l);
                long idx = index < 0 ? (long)l.len - 1 + index : index;
                if (idx < 0 || (size_t)idx >= l.len) {
                        warnx_("pushd: %d: directory stack index out of range", index);
                        sv_free(&l);
                        return 1;
                }
                rotate_left(&l, (size_t)idx);
                if (no_cd) {
                        /* bash: rotate the stack only, print nothing */
                        dirs_set_stack(sh, &l);
                        sv_free(&l);
                        return 0;
                }
                int st = dirs_apply(sh, &l, 1);
                sv_free(&l);
                if (st)
                        return st;
        } else if (i >= argc) {
                /* exchange the top two */
                strvec l;
                dirs_list(sh, &l);
                if (l.len < 2) {
                        warnx_("pushd: no other directory");
                        sv_free(&l);
                        return 1;
                }
                char* nullable t = l.v[0];
                l.v[0] = l.v[1];
                l.v[1] = t;
                if (no_cd) {
                        /* bash: nothing happens and nothing is printed */
                        sv_free(&l);
                        return 0;
                }
                int st = dirs_apply(sh, &l, 1);
                sv_free(&l);
                if (st)
                        return st;
        } else if (no_cd) {
                sv_push(&sh->dirstack, xstrdup(argv[i]));
        } else {
                const char* nullable pwd = var_get_str(sh->scope, "PWD");
                char* nullable cw = pwd && *pwd ? xstrdup(pwd) : getcwd(NULL, 0);
                char* nullable args[2] = {(char*)"pushd", argv[i]};
                if (bi_cd(sh, 2, args) != 0) {
                        free(cw);
                        return 1;
                }
                sv_push(&sh->dirstack, cw ? cw : xstrdup("?"));
        }
        dirs_print(sh, 0, 0);
        return 0;
}

int bi_popd(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int no_cd = 0, have_index = 0, index = 0;
        int i = 1;
        for (; i < argc; i++) {
                const char* nonnull a = argv[i];
                if (!strcmp(a, "-n")) {
                        no_cd = 1;
                } else if (!strcmp(a, "--")) {
                        i++;
                        break;
                } else if ((a[0] == '+' || a[0] == '-') &&
                           isdigit((unsigned char)a[1])) {
                        intmax_t iv = 0;
                        if (!sh_parse_int(a + 1, 10, 0, INT_MAX, &iv))
                                iv = INT_MAX;
                        have_index = 1;
                        index = a[0] == '+' ? (int)iv : -(int)iv;
                } else {
                        warnx_("popd: %s: invalid argument", a);
                        return 1;
                }
        }
        strvec l;
        dirs_list(sh, &l);
        if (have_index) {
                long idx = index < 0 ? (long)l.len - 1 + index : index;
                if (idx < 0 || (size_t)idx >= l.len) {
                        warnx_("popd: %d: directory stack index out of range", index);
                        sv_free(&l);
                        return 1;
                }
                /* +0 removes the current directory and cds to the new top */
                char* nullable cd_to = idx == 0 && l.len > 1 ? xstrdup(l.v[1]) : NULL;
                free(l.v[idx]);
                memmove(l.v + idx, l.v + idx + 1,
                        (l.len - idx - 1) * sizeof(char*));
                l.len--;
                if (cd_to) {
                        char* nullable args[2] = {(char*)"popd", cd_to};
                        if (bi_cd(sh, 2, args) != 0) {
                                free(cd_to);
                                sv_free(&l);
                                return 1;
                        }
                        free(cd_to);
                }
                dirs_set_stack(sh, &l);
        } else if (l.len < 2) {
                warnx_("popd: directory stack empty");
                sv_free(&l);
                return 1;
        } else if (no_cd) {
                free(l.v[1]);
                memmove(l.v + 1, l.v + 2, (l.len - 2) * sizeof(char*));
                l.len--;
                dirs_set_stack(sh, &l);
        } else {
                char* nullable args[2] = {(char*)"popd", l.v[1]};
                if (bi_cd(sh, 2, args) != 0) {
                        sv_free(&l);
                        return 1;
                }
                free(l.v[0]);
                memmove(l.v, l.v + 1, (l.len - 1) * sizeof(char*));
                l.len--;
                dirs_set_stack(sh, &l);
        }
        sv_free(&l);
        dirs_print(sh, 0, 0);
        return 0;
}

/* ================= stubs ================= */

int bi_disown(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int all = 0, running = 0, h_mode = 0;
        int i = 1;
        for (; i < argc; i++) {
                if (argv[i][0] != '-' || !argv[i][1])
                        break;
                if (!strcmp(argv[i], "--")) {
                        i++;
                        break;
                }
                for (char* nonnull q = argv[i] + 1; *q; q++) {
                        if (*q == 'a')
                                all = 1;
                        else if (*q == 'r')
                                running = 1;
                        else if (*q == 'h')
                                h_mode = 1;
                        else {
                                warnx_("disown: -%c: invalid option", *q);
                                fputs("disown: usage: disown [-h] [-ar] [jobspec ... | pid ...]\n", stderr);
                                return 2;
                        }
                }
        }
        if (i >= argc) {
                if (all || running) {
                        job* nullable j = sh->js.jobs;
                        while (j) {
                                job* nullable n = j->next;
                                int is_run = !j->done && !j->stopped;
                                if (!running || is_run) {
                                        if (h_mode)
                                                j->nohup = 1;
                                        else {
                                                sh_coproc_reap(sh, j);
                                                sh_job_remove(sh, j);
                                        }
                                }
                                j = n;
                        }
                        return 0;
                }
                job* nullable cur = sh->js.current;
                if (!cur) {
                        warnx_("disown: current: no such job");
                        return 1;
                }
                if (h_mode)
                        cur->nohup = 1;
                else {
                        sh_coproc_reap(sh, cur);
                        sh_job_remove(sh, cur);
                }
                return 0;
        }
        int status = 0;
        for (; i < argc; i++) {
                pid_t pid;
                job* nullable target;
                if (wait_pid_arg(argv[i], &pid))
                        target = job_by_pid(sh, pid);
                else {
                        if (argv[i][0] != '%')
                                warnx_("disown: warning: %s: job specification requires leading `%%'", argv[i]);
                        target = sh_job_by_spec(sh, argv[i]);
                }
                if (!target) {
                        warnx_("disown: %s: no such job", argv[i]);
                        status = 1;
                        continue;
                }
                if (h_mode) {
                        target->nohup = 1;
                        continue;
                }
                if (running && !(!target->done && !target->stopped))
                        continue;
                sh_coproc_reap(sh, target);
                sh_job_remove(sh, target);
        }
        return status;
}

int bi_bg(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        if (!sh->sess.job_control) {
                warnx_("bg: no job control");
                return 1;
        }
        int i = 1;
        for (; i < argc; i++) {
                char* nonnull a = argv[i];
                if (a[0] != '-' || !a[1])
                        break;
                if (!strcmp(a, "--")) {
                        i++;
                        break;
                }
                warnx_("bg: -%c: invalid option", a[1]);
                fputs("bg: usage: bg [job_spec ...]\n", stderr);
                return 2;
        }
        sh_job_poll(sh);
        int status = 0;
        int count = argc - i;
        int total = count ? count : 1;
        for (int k = 0; k < total; k++) {
                const char* nullable spec = count ? argv[i + k] : NULL;
                job* nullable j = spec ? sh_job_by_spec(sh, spec) : sh->js.current;
                if (!j) {
                        warnx_("bg: %s: no such job", spec ? spec : "current");
                        status = 1;
                        continue;
                }
                if (!j->job_control) {
                        warnx_("bg: job %d started without job control", j->id);
                        status = 1;
                        continue;
                }
                if (!j->done && !j->stopped) {
                        warnx_("bg: job %d already in background", j->id);
                        continue;
                }
                char mark = j == sh->js.current ? '+' : j == sh->js.previous ? '-'
                                                                             : ' ';
                if (mark == ' ')
                        printf("[%d] %s &\n", j->id, j->cmd ? j->cmd : "");
                else
                        printf("[%d]%c %s &\n", j->id, mark, j->cmd ? j->cmd : "");
                sh_job_bg(sh, j);
        }
        return status;
}

int bi_fg(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        if (!sh->sess.job_control) {
                warnx_("fg: no job control");
                return 1;
        }
        int i = 1;
        for (; i < argc; i++) {
                char* nonnull a = argv[i];
                if (a[0] != '-' || !a[1])
                        break;
                if (!strcmp(a, "--")) {
                        i++;
                        break;
                }
                warnx_("fg: -%c: invalid option", a[1]);
                fputs("fg: usage: fg [job_spec]\n", stderr);
                return 2;
        }
        sh_job_poll(sh);
        const char* nullable spec = i < argc && strcmp(argv[i], "&") ? argv[i] : NULL;
        job* nullable j = spec ? sh_job_by_spec(sh, spec) : sh->js.current;
        if (!j) {
                warnx_("fg: %s: no such job", spec ? spec : "current");
                return 1;
        }
        if (!j->job_control) {
                warnx_("fg: job %d started without job control", j->id);
                return 1;
        }
        return sh_job_fg_run(sh, j);
}

int bi_suspend(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int force = 0;
        int i = 1;
        for (; i < argc; i++) {
                char* nonnull a = argv[i];
                if (a[0] != '-' || !a[1])
                        break;
                if (!strcmp(a, "--")) {
                        i++;
                        break;
                }
                for (char* nonnull q = a + 1; *q; q++) {
                        if (*q == 'f')
                                force = 1;
                        else {
                                warnx_("suspend: -%c: invalid option", *q);
                                fputs("suspend: usage: suspend [-f]\n", stderr);
                                return 2;
                        }
                }
        }
        if (!force && !sh->sess.job_control) {
                warnx_("suspend: cannot suspend: no job control");
                return 1;
        }
        if (!force && sh->sess.login) {
                warnx_("suspend: cannot suspend a login shell");
                return 1;
        }
        fflush(NULL);
        kill(getpid(), SIGSTOP);
        return 0;
}

STUB(bi_logout, "logout: not a login shell")
int bi_bind(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        return evil_bind_command(sh, argc, argv);
}

int bi_history(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        return evil_history_command(sh, argc, argv);
}

int bi_fc(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        return evil_fc_command(sh, argc, argv);
}

int bi_enable(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int n_mode = 0, a_mode = 0, p_mode = 0, s_mode = 0, f_mode = 0, d_mode = 0;
        int i = 1;
        for (; i < argc; i++) {
                if (argv[i][0] != '-' || !argv[i][1])
                        break;
                if (!strcmp(argv[i], "--")) {
                        i++;
                        break;
                }
                for (char* nonnull q = argv[i] + 1; *q; q++) {
                        switch (*q) {
                        case 'n':
                                n_mode = 1;
                                break;
                        case 'a':
                                a_mode = 1;
                                break;
                        case 'p':
                                p_mode = 1;
                                break;
                        case 's':
                                s_mode = 1;
                                break;
                        case 'f':
                                f_mode = 1;
                                break;
                        case 'd':
                                d_mode = 1;
                                break;
                        default:
                                warnx_("enable: -%c: invalid option", *q);
                                return 2;
                        }
                }
        }
        (void)p_mode; /* -p only selects the (always reusable) output form */
        if (f_mode || d_mode) {
                warnx_("enable: dynamic loading not supported");
                return 1;
        }
        if (i >= argc) {
                strvec names;
                sv_init(&names);
                for (size_t k = 0; k < builtin_table_size(); k++) {
                        const builtin* nonnull bp = builtin_table_at(k);
                        const char* nonnull nm = bp->name;
                        int dis = is_disabled(sh, nm);
                        if (n_mode) {
                                if (!dis)
                                        continue;
                        } else if (!a_mode && dis) {
                                continue;
                        }
                        if (s_mode && !bp->special)
                                continue;
                        sv_push(&names, xstrdup(nm));
                }
                sh_qsort(names.v, names.len, sizeof(char*), str_ptr_cmp);
                for (size_t k = 0; k < names.len; k++)
                        printf("enable %s%s\n",
                               (n_mode || (a_mode && is_disabled(sh, names.v[k]))) ? "-n " : "",
                               names.v[k]);
                sv_free(&names);
                return 0;
        }
        int status = 0;
        for (; i < argc; i++) {
                if (!find_builtin_raw(argv[i])) {
                        warnx_("enable: %s: not a shell builtin", argv[i]);
                        status = 1;
                        continue;
                }
                set_disabled(sh, argv[i], n_mode);
        }
        return status;
}

#if EVIL_ENABLE_HELP
static const char* nullable help_find(const char* nonnull name)
{
        for (int i = 0; help_docs[i].name; i++)
                if (!strcmp(help_docs[i].name, name))
                        return help_docs[i].doc;
        return NULL;
}

static void help_print_topic(const char* nonnull name, int sflag, int dflag, int mflag)
{
        const char* nullable doc = help_find(name);
        if (!doc)
                return;
        const char* nullable nl = strchr(doc, '\n');
        size_t sl = nl ? (size_t)(nl - doc) : strlen(doc);
        const char* nonnull longdoc = nl ? nl + 1 : "";
        const char* nullable le = strchr(longdoc, '\n');
        size_t ll = le ? (size_t)(le - longdoc) : strlen(longdoc);
        if (dflag) {
                printf("%s - %.*s\n", name, (int)ll, longdoc);
                return;
        }
        if (mflag) {
                printf("NAME\n    %s - %.*s\n\n", name, (int)ll, longdoc);
                printf("SYNOPSIS\n    %.*s\n\n", (int)sl, doc);
                printf("DESCRIPTION\n");
                for (const char* nonnull p = longdoc; *p;) {
                        const char* nullable e = strchr(p, '\n');
                        size_t len = e ? (size_t)(e - p) : strlen(p);
                        printf("    %.*s\n", (int)len, p);
                        if (!e)
                                break;
                        p = e + 1;
                }
                printf("\nSEE ALSO\n    bash(1)\n\n");
                printf("IMPLEMENTATION\n    evil shell\n");
                return;
        }
        printf("%s: %.*s\n", name, (int)sl, doc);
        if (sflag)
                return;
        for (const char* nonnull p = longdoc; *p;) {
                const char* nullable e = strchr(p, '\n');
                size_t len = e ? (size_t)(e - p) : strlen(p);
                printf("    %.*s\n", (int)len, p);
                if (!e)
                        break;
                p = e + 1;
        }
}

int bi_help(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        (void)sh;
        int sflag = 0, dflag = 0, mflag = 0;
        int i = 1;
        for (; i < argc; i++) {
                if (argv[i][0] != '-' || !argv[i][1])
                        break;
                if (!strcmp(argv[i], "--")) {
                        i++;
                        break;
                }
                for (char* nonnull q = argv[i] + 1; *q; q++) {
                        switch (*q) {
                        case 'd':
                                dflag = 1;
                                break;
                        case 'm':
                                mflag = 1;
                                break;
                        case 's':
                                sflag = 1;
                                break;
                        default:
                                warnx_("help: -%c: invalid option", *q);
                                return 2;
                        }
                }
        }
        if (i >= argc) {
                printf("These shell commands are defined internally.  Type `help' to see this list.\n"
                       "Type `help name' to find out more about the function `name'.\n"
                       "Use `info bash' to find out more about the shell in general.\n"
                       "Use `man -k' or `info' to find out more about commands not in this list.\n\n"
                       "A star (*) next to a name means that the command is disabled.\n\n");
                for (size_t k = 0; k < builtin_table_size(); k++) {
                        const builtin* nonnull bp = builtin_table_at(k);
                        const char* nullable doc = help_find(bp->name);
                        const char* nullable nl = doc ? strchr(doc, '\n') : NULL;
                        size_t sl = doc ? (nl ? (size_t)(nl - doc) : strlen(doc)) : strlen(bp->name);
                        printf("%c %.*s\n", is_disabled(sh, bp->name) ? '*' : ' ',
                               (int)sl, doc ? doc : bp->name);
                }
                return 0;
        }
        if (strpbrk(argv[i], "*?[")) {
                printf("Shell commands matching keyword%s `", i + 1 < argc ? "s" : "");
                for (int k = i; k < argc; k++) {
                        fputs(k > i ? ", " : "", stdout);
                        fputs(argv[k], stdout);
                }
                printf("'\n\n");
        }
        int match_found = 0;
        const char* nonnull last = "";
        for (; i < argc; i++) {
                const char* nonnull pattern = argv[i];
                last = pattern;
                int this_found = 0;
                for (int pass = 1; pass <= 2; pass++) {
                        for (int k = 0; help_docs[k].name; k++) {
                                const char* nonnull name = help_docs[k].name;
                                int m;
                                if (pass == 1)
                                        m = !strcmp(pattern, name) ||
                                            fnmatch(pattern, name, 0) == 0;
                                else
                                        m = !strncmp(pattern, name, strlen(pattern));
                                if (!m)
                                        continue;
                                this_found = 1;
                                match_found++;
                                help_print_topic(name, sflag, dflag, mflag);
                        }
                        if (pass == 1 && this_found)
                                break;
                }
        }
        if (match_found == 0) {
                warnx_("no help topics match `%s'.  Try `help help' or `man -k %s' or `info %s'.",
                       last, last, last);
                return 1;
        }
        return 0;
}
#endif /* EVIL_ENABLE_HELP */

/* ================= table ================= */

int bi_colon(shell* nonnull, int, char* nullable* nonnull);

int bi_true(shell* nonnull, int, char* nullable* nonnull);

int bi_false(shell* nonnull, int, char* nullable* nonnull);

int bi_echo(shell* nonnull, int, char* nullable* nonnull);

int bi_cd(shell* nonnull, int, char* nullable* nonnull);

int bi_pwd(shell* nonnull, int, char* nullable* nonnull);

int bi_exit(shell* nonnull, int, char* nullable* nonnull);

int bi_return(shell* nonnull, int, char* nullable* nonnull);

int bi_break(shell* nonnull, int, char* nullable* nonnull);

int bi_continue(shell* nonnull, int, char* nullable* nonnull);

int bi_shift(shell* nonnull, int, char* nullable* nonnull);

int bi_set(shell* nonnull, int, char* nullable* nonnull);

int bi_shopt(shell* nonnull, int, char* nullable* nonnull);

int bi_trap(shell* nonnull, int, char* nullable* nonnull);

int bi_jobs(shell* nonnull, int, char* nullable* nonnull);

int bi_wait(shell* nonnull, int, char* nullable* nonnull);

int bi_kill(shell* nonnull, int, char* nullable* nonnull);

int bi_getopts(shell* nonnull, int, char* nullable* nonnull);

int bi_command(shell* nonnull, int, char* nullable* nonnull);

int bi_builtin(shell* nonnull, int, char* nullable* nonnull);

int bi_type(shell* nonnull, int, char* nullable* nonnull);

int bi_hash(shell* nonnull, int, char* nullable* nonnull);

int bi_let(shell* nonnull, int, char* nullable* nonnull);

int bi_alias(shell* nonnull, int, char* nullable* nonnull);

int bi_unalias(shell* nonnull, int, char* nullable* nonnull);

int bi_umask(shell* nonnull, int, char* nullable* nonnull);

int bi_ulimit(shell* nonnull, int, char* nullable* nonnull);

int bi_times(shell* nonnull, int, char* nullable* nonnull);

int bi_mapfile(shell* nonnull, int, char* nullable* nonnull);

int bi_eval(shell* nonnull, int, char* nullable* nonnull);

int bi_exec(shell* nonnull, int, char* nullable* nonnull);

int bi_source(shell* nonnull, int, char* nullable* nonnull);

int bi_dirs(shell* nonnull, int, char* nullable* nonnull);

int bi_pushd(shell* nonnull, int, char* nullable* nonnull);

int bi_popd(shell* nonnull, int, char* nullable* nonnull);

int bi_bg(shell* nonnull, int, char* nullable* nonnull);

int bi_fg(shell* nonnull, int, char* nullable* nonnull);

int bi_disown(shell* nonnull, int, char* nullable* nonnull);

int bi_suspend(shell* nonnull, int, char* nullable* nonnull);

int bi_logout(shell* nonnull, int, char* nullable* nonnull);

int bi_fc(shell* nonnull, int, char* nullable* nonnull);

int bi_history(shell* nonnull, int, char* nullable* nonnull);

int bi_bind(shell* nonnull, int, char* nullable* nonnull);

int bi_enable(shell* nonnull, int, char* nullable* nonnull);

static const char* nullable array_elem(shell* nonnull sh, const char* nonnull name, size_t idx)
{
        var* nullable v = var_find(sh->scope, name);
        if (!v || !(v->attrs & V_ARRAY))
                return NULL;
        return var_array_get(v, (intmax_t)idx);
}

int bi_caller(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        if (argc == 1) {
                const char* nullable src = array_elem(sh, "BASH_SOURCE", 1);
                if (!src)
                        return 1;
                const char* nullable ln = array_elem(sh, "BASH_LINENO", 0);
                printf("%s %s\n", ln ? ln : "", src);
                return 0;
        }
        intmax_t n = 0;
        if (!sh_parse_int(argv[1], 10, 0, INT_MAX, &n)) {
                if (argv[1][0] && strspn(argv[1], "0123456789") == strlen(argv[1]))
                        return 1; /* numeric overflow: no such frame (bash) */
                warnx_("caller: %s: invalid number", argv[1]);
                warnx_("caller: usage: caller [expr]");
                return 2;
        }
        const char* nullable fn = array_elem(sh, "FUNCNAME", (size_t)n + 1);
        if (!fn)
                return 1;
        const char* nullable src = array_elem(sh, "BASH_SOURCE", (size_t)n + 1);
        const char* nullable ln = array_elem(sh, "BASH_LINENO", (size_t)n);
        printf("%s %s %s\n", ln ? ln : "", fn, src ? src : "");
        return 0;
}

int bi_compgen(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        return evil_compgen_command(sh, argc, argv);
}

int bi_complete(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        return evil_complete_command(sh, argc, argv);
}

int bi_compopt(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        return evil_compopt_command(sh, argc, argv);
}

#if EVIL_ENABLE_HELP
int bi_help(shell* nonnull, int, char* nullable* nonnull);
#endif

#define BI_CACHE_N 32

#define BI_CACHE_NAME 32

static bi_cache_ent bi_cache[BI_CACHE_N];

int bi_caller(shell* nonnull, int, char* nullable* nonnull);

int bi_compgen(shell* nonnull, int, char* nullable* nonnull);

int bi_complete(shell* nonnull, int, char* nullable* nonnull);

int bi_compopt(shell* nonnull, int, char* nullable* nonnull);

int bi_test(shell* nonnull, int, char* nullable* nonnull);

int bi_printf(shell* nonnull, int, char* nullable* nonnull);

int bi_read(shell* nonnull, int, char* nullable* nonnull);

int bi_declare(shell* nonnull, int, char* nullable* nonnull);

int bi_typeset(shell* nonnull, int, char* nullable* nonnull);

int bi_local(shell* nonnull, int, char* nullable* nonnull);

int bi_export(shell* nonnull, int, char* nullable* nonnull);

int bi_readonly(shell* nonnull, int, char* nullable* nonnull);

int bi_unset(shell* nonnull, int, char* nullable* nonnull);

/* apply an option by name (used for inherited BASHOPTS/SHELLOPTS) */
void shopt_set_by_name(shell* nonnull sh, const char* nonnull name, int on);

void setopt_set_by_name(shell* nonnull sh, const char* nonnull name, int on);

static const builtin builtins[] = {
    {".", bi_source, 1},
    {":", bi_colon, 1},
    {"[", bi_test, 0},
    {"alias", bi_alias, 0},
    {"bg", bi_bg, 0},
    {"bind", bi_bind, 0},
    {"break", bi_break, 1},
    {"builtin", bi_builtin, 0},
    {"caller", bi_caller, 0},
    {"cd", bi_cd, 0},
    {"command", bi_command, 0},
    {"compgen", bi_compgen, 0},
    {"complete", bi_complete, 0},
    {"compopt", bi_compopt, 0},
    {"continue", bi_continue, 1},
    {"declare", bi_declare, 0},
    {"dirs", bi_dirs, 0},
    {"disown", bi_disown, 0},
    {"echo", bi_echo, 0},
    {"enable", bi_enable, 0},
    {"eval", bi_eval, 1},
    {"exec", bi_exec, 1},
    {"exit", bi_exit, 1},
    {"export", bi_export, 1},
    {"false", bi_false, 0},
    {"fc", bi_fc, 0},
    {"fg", bi_fg, 0},
    {"getopts", bi_getopts, 0},
    {"hash", bi_hash, 0},
#if EVIL_ENABLE_HELP
    {"help", bi_help, 0},
#endif
    {"history", bi_history, 0},
    {"jobs", bi_jobs, 0},
    {"kill", bi_kill, 0},
    {"let", bi_let, 0},
    {"local", bi_local, 0},
    {"logout", bi_logout, 0},
    {"mapfile", bi_mapfile, 0},
    {"popd", bi_popd, 0},
    {"printf", bi_printf, 0},
    {"pushd", bi_pushd, 0},
    {"pwd", bi_pwd, 0},
    {"read", bi_read, 0},
    {"readarray", bi_mapfile, 0},
    {"readonly", bi_readonly, 1},
    {"return", bi_return, 1},
    {"set", bi_set, 1},
    {"shift", bi_shift, 1},
    {"shopt", bi_shopt, 0},
    {"source", bi_source, 1},
    {"suspend", bi_suspend, 0},
    {"test", bi_test, 0},
    {"times", bi_times, 1},
    {"trap", bi_trap, 1},
    {"true", bi_true, 0},
    {"type", bi_type, 0},
    {"typeset", bi_typeset, 0},
    {"ulimit", bi_ulimit, 0},
    {"umask", bi_umask, 0},
    {"unalias", bi_unalias, 0},
    {"unset", bi_unset, 1},
    {"wait", bi_wait, 0},
};

static size_t builtin_table_size(void)
{
        return sizeof(builtins) / sizeof(builtins[0]);
}

static const builtin* nonnull builtin_table_at(size_t i)
{
        return &builtins[i];
}

/* the table above must stay sorted by name: this is a binary search */
static const builtin* nullable find_builtin_raw(const char* nonnull name)
{
        size_t lo = 0, hi = builtin_table_size();
        while (lo < hi) {
                size_t mid = lo + (hi - lo) / 2;
                int cmp = strcmp(builtins[mid].name, name);
                if (cmp == 0)
                        return &builtins[mid];
                if (cmp < 0)
                        lo = mid + 1;
                else
                        hi = mid;
        }
        return NULL;
}

static const builtin* nullable find_builtin_cached(const char* nonnull name)
{
        unsigned char c0 = (unsigned char)name[0];
        if (!c0)
                return NULL;
        unsigned char c1 = (unsigned char)name[1];
        bi_cache_ent* nonnull e = &bi_cache[(c0 * 33u + c1) & (BI_CACHE_N - 1)];
        if (e->bi && strcmp(e->name, name) == 0)
                return e->bi;
        const builtin* nullable bi = find_builtin_raw(name);
        if (bi) {
                size_t n = strlen(name);
                if (n < BI_CACHE_NAME) {
                        memcpy(e->name, name, n + 1);
                        e->bi = bi;
                }
        }
        return bi;
}

const builtin* nullable find_builtin(const shell* nonnull sh, const char* nonnull name)
{
        if (sh->cmds.disabled.len && is_disabled(sh, name))
                return NULL;
        return find_builtin_cached(name);
}

void shopt_all(const shell* nonnull sh, strvec* nonnull out)
{
        for (size_t k = 0; k < sizeof(shopt_defs) / sizeof(shopt_defs[0]); k++)
                if (*(const int*)((const char*)&sh->shopts + shopt_defs[k].offset))
                        sv_push(out, xstrdup(shopt_defs[k].name));
        for (extra_opt* nullable e = sh->extra_opts; e; e = e->next)
                if (e->kind == 0 && e->on)
                        sv_push(out, xstrdup(e->name));
        /* $BASHOPTS is sorted (bash) */
        if (out->len > 1)
                sh_qsort(out->v, out->len, sizeof(char*), str_ptr_cmp);
}

void shopt_init_defaults(shell* nonnull sh)
{
        /* options bash enables by default (we only track their state) */
        static const char* nullable const defaults[] = {"checkwinsize", "cmdhist",
                                                        "complete_fullquote", "extquote",
                                                        "force_fignore", "globasciiranges",
                                                        "hostcomplete",
                                                        "interactive_comments", "patsub_replacement",
                                                        "progcomp", "promptvars", "sourcepath", NULL};
        for (int i = 0; defaults[i]; i++) {
                /* real options (e.g. sourcepath) live in the table, not in
                 * the state-only extras; don't create a duplicate */
                int* nullable p = shopt_ptr(sh, defaults[i]);
                if (!p)
                        p = extra_opt_ptr(sh, defaults[i], 1);
                *p = 1;
        }
        /* bash's remaining options: tracked so listings match, even when
         * the behavior is not implemented (compat*, history, ...) */
        static const char* nullable const state_only[] = {
            "array_expand_once", "assoc_expand_once",
            "bash_source_fullpath", "cdspell", "checkhash", "checkjobs",
            "compat31", "compat32", "compat40", "compat41", "compat42",
            "compat43", "compat44", "direxpand", "dirspell", "gnu_errfmt",
            "histappend", "histreedit", "histverify", "lithist",
            "login_shell", "mailwarn", "no_empty_cmd_completion",
            "noexpand_translation", "progcomp_alias", "restricted_shell",
            "varredir_close", NULL};
        for (int i = 0; state_only[i]; i++)
                if (!shopt_ptr(sh, state_only[i]))
                        (void)extra_opt_ptr(sh, state_only[i], 1);
}

void shopt_set_by_name(shell* nonnull sh, const char* nonnull name, int on)
{
        int* nullable p = shopt_ptr(sh, name);
        if (!p)
                p = extra_opt_ptr(sh, name, 1);
        if (p)
                *p = on;
}

void setopt_set_by_name(shell* nonnull sh, const char* nonnull name, int on)
{
        if (!strcmp(name, "emacs") || !strcmp(name, "vi")) {
                set_editing_option(sh, name, on);
                return;
        }
        int* nullable p = set_option_ptr(sh, name);
        if (!p)
                p = set_extra_opt_ptr(sh, name, 1);
        if (p)
                *p = on;
        if (!strcmp(name, "monitor"))
                sh->sess.job_control = on;
}

/* ================= completion name enumerators ================= */

void sh_alias_all_names(strvec* nonnull out)
{
        for (alias_entry* nullable a = g_aliases; a; a = a->next)
                sv_push(out, xstrdup(a->name));
}

void sh_builtin_all_names(strvec* nonnull out)
{
        for (size_t k = 0; k < builtin_table_size(); k++)
                sv_push(out, xstrdup(builtin_table_at(k)->name));
}

void sh_keyword_all_names(strvec* nonnull out)
{
        static const char* nonnull const names[] = {
            "if", "then", "else", "elif", "fi", "case", "esac", "for",
            "select", "while", "until", "do", "done", "in", "function",
            "time", "{", "}", "!", "[[", "]]", "coproc"};
        for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); k++)
                sv_push(out, xstrdup(names[k]));
}

void sh_help_all_topics(strvec* nonnull out)
{
#if EVIL_ENABLE_HELP
        for (int k = 0; help_docs[k].name; k++)
                sv_push(out, xstrdup(help_docs[k].name));
        if (out->len > 1)
                sh_qsort(out->v, out->len, sizeof(char*), str_ptr_cmp);
#else
        (void)out;
#endif
}

void sh_setopt_all_names(strvec* nonnull out)
{
        for (int k = 0; option_names[k]; k++)
                sv_push(out, xstrdup(option_names[k]));
}

void sh_shopt_all_names(strvec* nonnull out)
{
        for (size_t k = 0; k < sizeof(shopt_defs) / sizeof(shopt_defs[0]); k++)
                sv_push(out, xstrdup(shopt_defs[k].name));
}

void sh_signal_all_names(strvec* nonnull out)
{
        sv_push(out, xstrdup("EXIT"));
        for (int i = 1; i < 65; i++) {
                char buf[64];
                if (i == 32 || i == 33) {
                        snprintf(buf, sizeof(buf), "SIGJUNK(%d)", i);
                        sv_push(out, xstrdup(buf));
                        continue;
                }
                const char* nullable nm = signal_display_name(i, buf, sizeof(buf));
                if (!nm)
                        continue;
                char full[80];
                snprintf(full, sizeof(full), "SIG%s", nm);
                sv_push(out, xstrdup(full));
        }
        sv_push(out, xstrdup("DEBUG"));
        sv_push(out, xstrdup("ERR"));
        sv_push(out, xstrdup("RETURN"));
}
