// vim: set sw=8 ts=8 et:
#include "exec.h"

#include "builtins.h"
#include "expand.h"
#include "input.h"
#include "parser.h"

#if defined(HAVE_READLINE)
#include <readline/history.h>
#include <readline/readline.h>
#endif

static int repl(shell* nonnull sh)
{
        strbuf pending;
        sb_init(&pending);
        int status = 0;
#if defined(HAVE_READLINE)
        using_history();
#endif
        for (;;) {
                if (sh->opts.notify)
                        sh_jobs_notify(sh);
                const char* nullable raw = pending.len ? var_get_str(sh->scope, "PS2")
                                                       : var_get_str(sh->scope, "PS1");
                if (!raw)
                        raw = pending.len ? "> " : "$ ";
                char* nonnull prompt = sh_prompt_expand(sh, raw);
#if defined(HAVE_READLINE)
                char* nullable line = readline(prompt);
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
                char* nullable line = NULL;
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
                parser_init_at(&p, &a, pending.s, pending.len, 1, sh->shopts.extglob, NULL);
                p.no_error_output = 1; /* completeness probe */
                parser_enable_alias(&p, sh->shopts.expand_aliases, sh_alias_lookup);
                p.braceexpand = sh->opts.braceexpand;
                p.shell_braceexpand = sh->opts.braceexpand;
                command* nullable c = parse_script(&p);
                int incomplete = p.lx.hd.incomplete ||
                                 (!c && p.err.severity == PSEV_INCOMPLETE);
                arena_destroy(&a);
                if (incomplete)
                        continue;
                if (!c) {
                        sh_exec_text(sh, pending.s);
                        sb_free(&pending);
                        sb_init(&pending);
                        continue;
                }
                status = sh_run_top(sh, pending.s, 1);
                sb_free(&pending);
                sb_init(&pending);
                if (sh->xs.exn_kind == EXN_EXIT) {
                        sh->xs.exn_kind = EXN_NONE;
                        break;
                }
        }
        sb_free(&pending);
        return status;
}

/* Non-interactive stdin: parse and run one command at a time. The input
 * stack reads a pipe one byte at a time (like bash) so child commands and
 * `read' see the rest; a seekable fd is buffered and synced before exec. */
static int run_stream(shell* nonnull sh, int fd)
{
        input_source* nullable limit = sh->ps.input;
        input_push_fd(&sh->ps.input, fd);
        int status = sh_run_input(sh, limit);
        while (sh->ps.input != limit)
                input_pop(&sh->ps.input);
        if (sh->xs.exn_kind == EXN_EXIT)
                sh->xs.exn_kind = EXN_NONE;
        return status;
}

static int file_readable(const char* nullable p)
{
        return p && *p && access(p, R_OK) == 0;
}

/* bash resolves a script file without '/' through PATH */
static char* nullable find_script_path(const char* nonnull name)
{
        if (strchr(name, '/'))
                return xstrdup(name);
        /* bash first tries the literal path, then searches PATH */
        if (access(name, R_OK) == 0)
                return xstrdup(name);
        const char* nullable path = getenv("PATH");
        if (!path)
                path = SH_DEFAULT_PATH;
        const char* nullable cur = path;
        char* nullable cand;
        while ((cand = path_search_next(path, &cur, name))) {
                if (access(cand, X_OK) == 0)
                        return cand;
                free(cand);
        }
        return NULL;
}

/* bash startup files: profile for login shells, rc for interactive,
 * BASH_ENV for non-interactive shells */
static void run_startup_files(shell* nonnull sh, int login, int interactive, int norc, int noprofile,
                              const char* nullable rcfile)
{
        char* nullable home = var_get_str(sh->scope, "HOME");
        if (login) {
                if (noprofile)
                        return;
                if (file_readable("/etc/profile"))
                        sh_source(sh, "/etc/profile", 0, NULL);
                static const char* nullable const profs[] = {".bash_profile", ".bash_login", ".profile", NULL};
                for (int k = 0; home && profs[k]; k++) {
                        strbuf b;
                        sb_init(&b);
                        sb_printf(&b, "%s/%s", home, profs[k]);
                        int ok = file_readable(b.s);
                        char* nonnull path = sb_finish(&b);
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
                        const char* nullable names[] = {".evilrc", ".bashrc", NULL};
                        for (int k = 0; names[k]; k++) {
                                strbuf b;
                                sb_init(&b);
                                sb_printf(&b, "%s/%s", home, names[k]);
                                char* nonnull path = sb_finish(&b);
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
        const char* nullable be = var_get_str(sh->scope, "BASH_ENV");
        if (be && *be) {
                char* nonnull path = expand_to_string(sh, be);
                if (file_readable(path))
                        sh_source(sh, path, 0, NULL);
                free(path);
        }
}

int main(int argc, char* nullable* nonnull argv)
{
        setlocale(LC_ALL, "");
        shell sh;
        shell_init(&sh, environ);

        int cmd_string = 0, force_stdin = 0, interactive = 0;
        int login = argv[0] && argv[0][0] == '-';
        int norc = 0, noprofile = 0;
        const char* nullable rcfile = NULL;
        const char* nullable command = NULL;
        int i = 1;
        int saw_short = 0; /* GNU long options must precede short ones */
        for (; i < argc; i++) {
                char* nonnull a = argv[i];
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
                                sh.opts.posix = 1;
                        } else if (!strcmp(a, "--verbose")) {
                                sh.opts.verbose = 1;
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
                for (char* nonnull q = a + 1; *q; q++) {
                        char c = *q;
                        /* bash ignores the sign for -c/-s/-l (parse_shell_options) */
                        if (c == 'c' || c == 's' || c == 'l') {
                                if (c == 'c')
                                        cmd_string = 1;
                                else if (c == 's')
                                        force_stdin = 1;
                                else
                                        login = 1;
                                continue;
                        }
                        if (c == 'i') {
                                interactive = on;
                                continue;
                        }
                        if (c == 'r') {
                                sh.opts.restricted = 1;
                                continue;
                        }
                        if (c == 'o' || c == 'O') {
                                if (i + 1 >= argc)
                                        continue;
                                char* nonnull optname = argv[++i];
                                if (c == 'o') {
                                        char opt[3] = {on ? '-' : '+', 'o', 0};
                                        char* nullable setargs[3] = {(char*)"set", opt, optname};
                                        sh_run_builtin_argv(&sh, 3, setargs);
                                } else {
                                        char* nullable shargs[3] = {(char*)"shopt", (char*)(on ? "-s" : "-u"),
                                                                    optname};
                                        sh_run_builtin_argv(&sh, 3, shargs);
                                }
                                continue;
                        }
                        char opt[3] = {on ? '-' : '+', c, 0};
                        char* nullable setargs[2] = {(char*)"set", opt};
                        if (sh_run_builtin_argv(&sh, 2, setargs) != 0)
                                return 2; /* bash: invalid option is a usage error */
                }
        }

        if (cmd_string) {
                if (i >= argc) {
                        fprintf(stderr, "evil: -c: option requires an argument\n");
                        return 2;
                }
                command = argv[i++];
                if (i < argc) {
                        sh.cf.argv0 = xstrdup(argv[i]);
                        sh.cf.argv = &argv[i + 1];
                        sh.cf.argc = argc - i - 1;
                } else {
                        /* bash: $0 is the shell as invoked */
                        sh.cf.argv0 = xstrdup(argv[0]);
                        sh.cf.argv = NULL;
                        sh.cf.argc = 0;
                }
        } else if (!force_stdin && i < argc) {
                sh.cf.argv0 = xstrdup(argv[i]);
                sh.cf.argv = &argv[i + 1];
                sh.cf.argc = argc - i - 1;
                var* nonnull bs = var_set(sh.scope, "BASH_SOURCE");
                bs->attrs |= V_ARRAY;
                var_array_set(bs, 0, argv[i]);
                var* nonnull bl = var_set(sh.scope, "BASH_LINENO");
                bl->attrs |= V_ARRAY;
                var_array_set(bl, 0, "0");
        } else {
                sh.cf.argv0 = xstrdup("evil");
                sh.cf.argv = &argv[i];
                sh.cf.argc = argc - i;
        }

        if (sh.shopts.extdebug)
                sh_args_init(&sh); /* BASH_ARGC/BASH_ARGV main frame */
        if (!interactive && !cmd_string && (force_stdin || i >= argc) && isatty(0))
                interactive = 1;
        sh.sess.interactive = interactive;
        sh.sess.login = login;
        if (interactive && !var_find(sh.globals, "PS1")) {
                /* bash only gives PS1 a default in interactive shells */
                var* nonnull ps1 = var_create(sh.globals, "PS1");
                ps1->value = xstrdup("\\s-\\v\\$ ");
        }
        if (interactive && sh.opts.monitor == 0)
                sh.opts.monitor = 1; /* bash enables job control interactively */
        sh_job_init_control(&sh);

        if (!sh.opts.noexec)
                run_startup_files(&sh, login, interactive, norc, noprofile, rcfile);

        if (force_stdin)
                sh.ps.mode_s = 1;
        int status = 0;
        if (cmd_string) {
                sh.ps.mode_c = 1;
                if (sh.opts.verbose) {
                        fflush(stdout);
                        fputs(command, stderr);
                        if (*command && command[strlen(command) - 1] != '\n')
                                fputc('\n', stderr);
                }
                input_source* nullable limit = sh.ps.input;
                input_push_string(&sh.ps.input, command, strlen(command));
                status = sh_run_input(&sh, limit);
                while (sh.ps.input != limit)
                        input_pop(&sh.ps.input);
        } else if (!force_stdin && i < argc) {
                sh.ps.script_mode = 1;
                char* nullable script_file = find_script_path(argv[i]);
                if (!script_file) {
                        warnx_("%s: No such file or directory", argv[i]);
                        return 127;
                }
                int fd = open(script_file, O_RDONLY | O_CLOEXEC);
                if (fd < 0) {
                        warnx_("%s: %s", script_file, strerror(errno));
                        free(script_file);
                        return 127;
                }
                int seekable = lseek(fd, 0, SEEK_CUR) >= 0;
                char magic[4];
                ssize_t m = read(fd, magic, sizeof(magic));
                if (m < 0)
                        m = 0;
                if (m == 4 && (unsigned char)magic[0] == 0x7f &&
                    !strncmp(magic + 1, "ELF", 3)) {
                        warnx_("%s: cannot execute binary file", argv[i]);
                        close(fd);
                        free(script_file);
                        return 126;
                }
                if (m > 0 && seekable)
                        lseek(fd, -(off_t)m, SEEK_CUR);
                input_source* nullable limit = sh.ps.input;
                input_push_fd(&sh.ps.input, fd);
                if (m > 0 && !seekable)
                        input_push_string(&sh.ps.input, magic, (size_t)m);
                status = sh_run_input(&sh, limit);
                while (sh.ps.input != limit)
                        input_pop(&sh.ps.input);
                close(fd);
                free(script_file);
        } else if (interactive) {
                status = repl(&sh);
        } else {
                sh.ps.mode_s = 1;
                status = run_stream(&sh, 0);
        }

        /* EXIT trap */
        exn_frame f;
        f.prev = NULL;
        f.arena_depth = sh.ec.scratch_depth;
        sh.xs.exn = &f;
        sh.lc.status = status;
        if (setjmp(f.jb) == 0) {
                sh_run_exit_trap(&sh);
        } else {
                if (sh.xs.exn_kind == EXN_EXIT)
                        status = sh.xs.exn_code;
        }
        sh.xs.exn = NULL;
        if (sh.sess.interactive && sh.sess.login && sh.shopts.huponexit)
                sh_job_hangup_all(&sh);
        fflush(NULL);
        return status;
}
