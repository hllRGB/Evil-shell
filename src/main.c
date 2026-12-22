// vim: set sw=8 ts=8 et:
#include "exec.h"

#include "builtins.h"
#include "expand.h"
#include "parser.h"

#if defined(HAVE_READLINE)
#include <readline/history.h>
#include <readline/readline.h>
#endif

static char* read_fd_all(int fd)
{
        strbuf b;
        sb_init(&b);
        char buf[8192];
        for (;;) {
                ssize_t n = read(fd, buf, sizeof(buf));
                if (n < 0 && errno == EINTR)
                        continue;
                if (n <= 0)
                        break;
                sb_putn(&b, buf, (size_t)n);
        }
        return sb_finish(&b);
}

static char* read_file(const char* path)
{
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
                warnx_("%s: %s", path, strerror(errno));
                return NULL;
        }
        char* text = read_fd_all(fd);
        close(fd);
        return text;
}

static int run_top(shell* sh, const char* text, int resume_top_level)
{
        exn_frame f;
        f.prev = NULL;
        f.redir_depth = sh_redirect_depth();
        sh->exn = &f;
        int status = 0;
        if (setjmp(f.jb) == 0) {
                status = sh_exec_text_reuse(sh, text, resume_top_level);
        } else {
                sh_unwind_redirects(f.redir_depth);
                switch (sh->exn_kind) {
                case EXN_EXIT:
                case EXN_RETURN:
                case EXN_ERREXIT:
                case EXN_FATAL:
                case EXN_ARITH:
                case EXN_ABORT:
                        status = sh->exn_code;
                        break;
                default:
                        status = sh->last_status;
                        break;
                }
        }
        sh->exn = NULL;
        return status;
}

static char* expand_prompt(shell* sh, const char* ps)
{
        strbuf b;
        sb_init(&b);
        char host[256] = "";
        gethostname(host, sizeof(host));
        for (const char* p = ps; *p; p++) {
                if (*p != '\\' || !p[1]) {
                        sb_putc(&b, *p);
                        continue;
                }
                p++;
                switch (*p) {
                case 'u': {
                        const char* u = var_get_str(sh->scope, "USER");
                        if (!u) {
                                struct passwd* pw = getpwuid(getuid());
                                u = pw ? pw->pw_name : "";
                        }
                        sb_puts(&b, u);
                        break;
                }
                case 'h':
                case 'H': {
                        char h[256];
                        snprintf(h, sizeof(h), "%s", host);
                        if (*p == 'h') {
                                char* dot = strchr(h, '.');
                                if (dot)
                                        *dot = 0;
                        }
                        sb_puts(&b, h);
                        break;
                }
                case 'w':
                case 'W': {
                        const char* pwd = var_get_str(sh->scope, "PWD");
                        if (!pwd)
                                pwd = ".";
                        const char* home = var_get_str(sh->scope, "HOME");
                        strbuf tmp;
                        sb_init(&tmp);
                        if (home && *home && !strncmp(pwd, home, strlen(home)))
                                sb_printf(&tmp, "~%s", pwd + strlen(home));
                        else
                                sb_puts(&tmp, pwd);
                        char* full = sb_finish(&tmp);
                        if (*p == 'W') {
                                char* slash = strrchr(full, '/');
                                if (slash && slash[1])
                                        sb_puts(&b, slash + 1);
                                else
                                        sb_puts(&b, full);
                        } else {
                                sb_puts(&b, full);
                        }
                        free(full);
                        break;
                }
                case '$':
                        sb_putc(&b, geteuid() == 0 ? '#' : '$');
                        break;
                case 's':
                        sb_puts(&b, "evil");
                        break;
                case 'v':
                        sb_puts(&b, "0.1");
                        break;
                case 'e':
                        sb_putc(&b, 27);
                        break;
                case 'n':
                        sb_putc(&b, '\n');
                        break;
                case '\\':
                        sb_putc(&b, '\\');
                        break;
                case '[':
                case ']':
                        break;
                default:
                        sb_putc(&b, '\\');
                        sb_putc(&b, *p);
                        break;
                }
        }
        return sb_finish(&b);
}

static int repl(shell* sh)
{
        strbuf pending;
        sb_init(&pending);
        int status = 0;
#if defined(HAVE_READLINE)
        using_history();
#endif
        for (;;) {
                const char* raw = pending.len ? var_get_str(sh->scope, "PS2")
                                              : var_get_str(sh->scope, "PS1");
                if (!raw)
                        raw = pending.len ? "> " : "$ ";
                char* prompt = expand_prompt(sh, raw);
#if defined(HAVE_READLINE)
                char* line = readline(prompt);
                free(prompt);
                if (!line)
                        break;
                if (*line && pending.len == 0)
                        add_history(line);
                sb_puts(&pending, line);
                sb_putc(&pending, '\n');
                free(line);
#else
                fputs(prompt, stderr);
                fflush(stderr);
                free(prompt);
                char* line = NULL;
                size_t cap = 0;
                ssize_t n = getline(&line, &cap, stdin);
                if (n < 0) {
                        free(line);
                        break;
                }
                sb_putn(&pending, line, (size_t)n);
                free(line);
#endif
                /* completeness check with a scratch parser */
                arena a;
                arena_init(&a);
                parser p;
                parser_init_at(&p, &a, pending.s, pending.len, 1, 1, NULL);
                parser_enable_alias(&p, sh->shopt_expand_aliases, sh_alias_lookup);
                p.braceexpand = sh->opt_braceexpand;
                command* c = parse_script(&p);
                int incomplete = (!c && p.err.severity == PSEV_INCOMPLETE);
                arena_destroy(&a);
                if (incomplete)
                        continue;
                if (!c) {
                        sh_exec_text(sh, pending.s);
                        sb_free(&pending);
                        sb_init(&pending);
                        continue;
                }
                status = run_top(sh, pending.s, 1);
                sb_free(&pending);
                sb_init(&pending);
                if (sh->exn_kind == EXN_EXIT) {
                        sh->exn_kind = EXN_NONE;
                        break;
                }
        }
        sb_free(&pending);
        return status;
}

/* Line reader for the shell's own input. A pipe cannot be seeked back, so
 * it is read one byte at a time (like bash) and child commands / `read'
 * see everything after the current command. A seekable input is buffered
 * and rewound to its logical position before a command runs. */
typedef struct stream_reader {
        int fd;
        int seekable;
        char buf[4096];
        size_t pos, len;
} stream_reader;

static int sr_fill(stream_reader* r)
{
        size_t want = r->seekable ? sizeof(r->buf) : 1;
        for (;;) {
                ssize_t n = read(r->fd, r->buf, want);
                if (n < 0 && errno == EINTR)
                        continue;
                if (n <= 0) {
                        r->pos = r->len = 0;
                        return 0;
                }
                r->pos = 0;
                r->len = (size_t)n;
                return 1;
        }
}

/* append one line to OUT; -1 at EOF */
static ssize_t sr_getline(stream_reader* r, strbuf* out)
{
        size_t got = 0;
        for (;;) {
                if (r->pos == r->len && !sr_fill(r))
                        break;
                char c = r->buf[r->pos++];
                sb_putc(out, c);
                got++;
                if (c == '\n')
                        break;
        }
        return got ? (ssize_t)got : -1;
}

/* give the unconsumed bytes back to the fd before running a command */
static void sr_sync(stream_reader* r)
{
        if (r->pos < r->len && r->seekable)
                lseek(r->fd, -(off_t)(r->len - r->pos), SEEK_CUR);
        r->pos = r->len = 0;
}

/* Non-interactive stdin: parse and run one command at a time. */
static int run_stream(shell* sh, int fd)
{
        stream_reader rd = {.fd = fd, .seekable = lseek(fd, 0, SEEK_CUR) >= 0};
        strbuf pending;
        sb_init(&pending);
        int status = 0;
        for (;;) {
                ssize_t n = sr_getline(&rd, &pending);
                if (n < 0)
                        break;

                /* completeness check with a scratch parser */
                arena a;
                arena_init(&a);
                parser p;
                parser_init_at(&p, &a, pending.s, pending.len, 1, 1, NULL);
                parser_enable_alias(&p, sh->shopt_expand_aliases, sh_alias_lookup);
                p.braceexpand = sh->opt_braceexpand;
                command* c = parse_script(&p);
                int incomplete = (!c && p.err.severity == PSEV_INCOMPLETE);
                arena_destroy(&a);
                if (incomplete)
                        continue;
                sr_sync(&rd);
                status = run_top(sh, pending.s, 1);
                sb_free(&pending);
                sb_init(&pending);
                if (sh->exn_kind == EXN_EXIT) {
                        sh->exn_kind = EXN_NONE;
                        break;
                }
        }
        /* an unterminated construct at EOF still has to report */
        if (pending.len) {
                sr_sync(&rd);
                status = run_top(sh, pending.s, 1);
        }
        sb_free(&pending);
        return status;
}

static int file_readable(const char* p)
{
        return p && *p && access(p, R_OK) == 0;
}

/* bash resolves a script file without '/' through PATH */
static char* find_script_path(const char* name)
{
        if (strchr(name, '/'))
                return xstrdup(name);
        /* bash first tries the literal path, then searches PATH */
        if (access(name, R_OK) == 0)
                return xstrdup(name);
        const char* path = getenv("PATH");
        if (!path)
                path = "/usr/local/sbin:/usr/local/bin:/usr/bin";
        char* pc = xstrdup(path);
        char* save = NULL;
        char* res = NULL;
        for (char* d = strtok_r(pc, ":", &save); d; d = strtok_r(NULL, ":", &save)) {
                if (!*d)
                        d = ".";
                strbuf b;
                sb_init(&b);
                sb_printf(&b, "%s/%s", d, name);
                if (access(b.s, X_OK) == 0) {
                        res = sb_finish(&b);
                        break;
                }
                sb_free(&b);
        }
        free(pc);
        return res;
}

/* bash startup files: profile for login shells, rc for interactive,
 * BASH_ENV for non-interactive shells */
static void run_startup_files(shell* sh, int login, int interactive, int norc, int noprofile,
                              const char* rcfile)
{
        char* home = var_get_str(sh->scope, "HOME");
        if (login) {
                if (noprofile)
                        return;
                if (file_readable("/etc/profile"))
                        sh_source(sh, "/etc/profile", 0, NULL);
                static const char* const profs[] = {".bash_profile", ".bash_login", ".profile", NULL};
                for (int k = 0; home && profs[k]; k++) {
                        strbuf b;
                        sb_init(&b);
                        sb_printf(&b, "%s/%s", home, profs[k]);
                        int ok = file_readable(b.s);
                        char* path = sb_finish(&b);
                        if (ok) {
                                sh_source(sh, path, 0, NULL);
                                free(path);
                                break;
                        }
                        free(path);
                }
                return;
        }
        if (interactive) {
                if (norc)
                        return;
                if (rcfile) {
                        sh_source(sh, rcfile, 0, NULL);
                        return;
                }
                if (home) {
                        /* evil-specific rc takes precedence over .bashrc */
                        const char* names[] = {".evilrc", ".bashrc", NULL};
                        for (int k = 0; names[k]; k++) {
                                strbuf b;
                                sb_init(&b);
                                sb_printf(&b, "%s/%s", home, names[k]);
                                char* path = sb_finish(&b);
                                int ok = file_readable(path);
                                if (ok)
                                        sh_source(sh, path, 0, NULL);
                                free(path);
                                if (ok)
                                        break;
                        }
                }
                return;
        }
        const char* be = var_get_str(sh->scope, "BASH_ENV");
        if (be && *be) {
                char* path = expand_to_string(sh, be);
                if (file_readable(path))
                        sh_source(sh, path, 0, NULL);
                free(path);
        }
}

int main(int argc, char** argv)
{
        setlocale(LC_ALL, "");
        shell sh;
        shell_init(&sh, environ);

        int cmd_string = 0, force_stdin = 0, interactive = 0;
        int login = argv[0] && argv[0][0] == '-';
        int norc = 0, noprofile = 0;
        const char* rcfile = NULL;
        const char* command = NULL;
        int i = 1;
        int saw_short = 0; /* GNU long options must precede short ones */
        for (; i < argc; i++) {
                char* a = argv[i];
                if (!strcmp(a, "--")) {
                        i++;
                        break;
                }
                if (a[0] == '-' && a[1] == '-') {
                        if (saw_short) {
                                fprintf(stderr, "evil: %s: invalid option\n", a);
                                return 2;
                        }
                        if (!strcmp(a, "--login")) {
                                login = 1;
                        } else if (!strcmp(a, "--norc")) {
                                norc = 1;
                        } else if (!strcmp(a, "--noprofile")) {
                                noprofile = 1;
                        } else if ((!strcmp(a, "--rcfile") || !strcmp(a, "--init-file")) && i + 1 < argc) {
                                rcfile = argv[++i];
                        } else if (!strcmp(a, "--posix")) {
                                sh.opt_posix = 1;
                        } else if (!strcmp(a, "--verbose")) {
                                sh.opt_verbose = 1;
                        } else if (!strcmp(a, "--version")) {
                                printf("evil 0.1\n");
                                return 0;
                        } else if (!strcmp(a, "--help")) {
                                printf("usage: evil [options] [script [args]]\n"
                                       "  -c string   execute string\n"
                                       "  -s          read from stdin\n"
                                       "  -i          interactive\n"
                                       "  -l          login shell\n");
                                return 0;
                        } else {
                                fprintf(stderr, "evil: %s: invalid option\n", a);
                                return 2;
                        }
                        continue;
                }
                if (!strcmp(a, "-")) {
                        i++; /* end of options */
                        break;
                }
                /* bash accepts -rcfile/-init-file as synonyms for --rcfile */
                if (!strcmp(a, "-rcfile") || !strcmp(a, "-init-file")) {
                        if (i + 1 < argc)
                                rcfile = argv[++i];
                        continue;
                }
                if (a[0] != '-' && a[0] != '+')
                        break;
                saw_short = 1;
                int on = a[0] == '-';
                for (char* q = a + 1; *q; q++) {
                        char c = *q;
                        if (c == 'c' || c == 's' || c == 'i' || c == 'l') {
                                if (!on)
                                        continue;
                                if (c == 'c')
                                        cmd_string = 1;
                                else if (c == 's')
                                        force_stdin = 1;
                                else if (c == 'i')
                                        interactive = 1;
                                else
                                        login = 1;
                                continue;
                        }
                        if (c == 'r')
                                continue; /* restricted mode: accepted, not enforced */
                        if (c == 'o' || c == 'O') {
                                if (i + 1 >= argc)
                                        continue;
                                char* optname = argv[++i];
                                if (c == 'o') {
                                        char opt[3] = {on ? '-' : '+', 'o', 0};
                                        char* setargs[3] = {(char*)"set", opt, optname};
                                        sh_run_builtin_argv(&sh, 3, setargs);
                                } else {
                                        char* shargs[3] = {(char*)"shopt", (char*)(on ? "-s" : "-u"),
                                                           optname};
                                        sh_run_builtin_argv(&sh, 3, shargs);
                                }
                                continue;
                        }
                        char opt[3] = {on ? '-' : '+', c, 0};
                        char* setargs[2] = {(char*)"set", opt};
                        sh_run_builtin_argv(&sh, 2, setargs);
                }
        }

        if (cmd_string) {
                if (i >= argc) {
                        fprintf(stderr, "evil: -c: option requires an argument\n");
                        return 2;
                }
                command = argv[i++];
                if (i < argc) {
                        sh.argv0 = xstrdup(argv[i]);
                        sh.argv = &argv[i + 1];
                        sh.argc = argc - i - 1;
                } else {
                        /* bash: $0 is the shell as invoked */
                        sh.argv0 = xstrdup(argv[0]);
                        sh.argv = NULL;
                        sh.argc = 0;
                }
        } else if (!force_stdin && i < argc) {
                sh.argv0 = xstrdup(argv[i]);
                sh.argv = &argv[i + 1];
                sh.argc = argc - i - 1;
                var* bs = var_set(sh.scope, "BASH_SOURCE");
                bs->attrs |= V_ARRAY;
                var_array_set(bs, 0, argv[i]);
                var* bl = var_set(sh.scope, "BASH_LINENO");
                bl->attrs |= V_ARRAY;
                var_array_set(bl, 0, "0");
        } else {
                sh.argv0 = xstrdup("evil");
                sh.argv = &argv[i];
                sh.argc = argc - i;
        }

        sh_args_init(&sh); /* BASH_ARGC/BASH_ARGV main frame */
        if (!interactive && !cmd_string && (force_stdin || i >= argc) && isatty(0))
                interactive = 1;
        sh.interactive = interactive;
        if (interactive && sh.opt_monitor == 0)
                sh.opt_monitor = 1; /* bash enables job control interactively */

        if (!sh.opt_noexec)
                run_startup_files(&sh, login, interactive, norc, noprofile, rcfile);

        if (force_stdin)
                sh.mode_s = 1;
        int status = 0;
        if (cmd_string) {
                sh.mode_c = 1;
                status = run_top(&sh, command, 0);
        } else if (!force_stdin && i < argc) {
                sh.script_mode = 1;
                sh.script_path = argv[i];
                char* script_file = find_script_path(argv[i]);
                if (!script_file) {
                        warnx_("%s: No such file or directory", argv[i]);
                        return 127;
                }
                char* text = read_file(script_file);
                free(script_file);
                if (!text)
                        return 127;
                if ((unsigned char)text[0] == 0x7f && !strncmp(text + 1, "ELF", 3)) {
                        warnx_("%s: cannot execute binary file", argv[i]);
                        free(text);
                        return 126;
                }
                status = run_top(&sh, text, 1);
                free(text);
        } else if (interactive) {
                status = repl(&sh);
        } else {
                sh.mode_s = 1;
                status = run_stream(&sh, 0);
        }

        /* EXIT trap */
        exn_frame f;
        f.prev = NULL;
        sh.exn = &f;
        sh.last_status = status;
        if (setjmp(f.jb) == 0) {
                sh_run_exit_trap(&sh);
        } else {
                if (sh.exn_kind == EXN_EXIT)
                        status = sh.exn_code;
        }
        sh.exn = NULL;
        fflush(NULL);
        return status;
}
