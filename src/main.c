// vim: set sw=8 ts=8 et:
#include "exec.h"

#include "builtins.h"
#include "evil_readline.h"
#include "expand.h"
#include "input.h"
#include "parser.h"

#include <pwd.h>
#include <sys/stat.h>

#ifndef EVIL_SYSTEM_RCFILE
#define EVIL_SYSTEM_RCFILE ""
#endif
#ifndef EVIL_SYSTEM_PROFILE
#define EVIL_SYSTEM_PROFILE ""
#endif

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
/* keep leak checking opt-in even when a child clears the environment */
const char* __asan_default_options(void)
{
        return "detect_leaks=0";
}
#endif
#endif

static int repl(shell* nonnull sh)
{
        strbuf pending;
        sb_init(&pending);
        int status = 0;
        evil_readline_init();
        for (;;) {
                if (sh->opts.notify)
                        sh_jobs_notify(sh);
                if (pending.len == 0) {
                        int pcst = evil_prompt_run_command(sh);
                        if (sh->xs.exn_kind == EXN_EXIT || sh->xs.exn_kind == EXN_FATAL) {
                                status = pcst;
                                sh->xs.exn_kind = EXN_NONE;
                                break;
                        }
                }
                const char* nullable raw = pending.len ? var_get_str(sh->scope, "PS2")
                                                       : var_get_str(sh->scope, "PS1");
                if (!raw)
                        raw = pending.len ? "> " : "$ ";
                char* nonnull prompt = sh_prompt_expand_ex(sh, raw, evil_readline_is_enabled());
                char* nullable line = evil_readline_read(prompt);
                free(prompt);
                if (evil_readline_take_interrupt()) {
                        if (pending.len) {
                                sb_free(&pending);
                                sb_init(&pending);
                        }
                        sh->lc.status = 130;
                        continue;
                }
                if (sh->xs.exn_kind == EXN_EXIT) {
                        status = sh->xs.exn_code;
                        sh->xs.exn_kind = EXN_NONE;
                        free(line);
                        break;
                }
                if (!line)
                        break;
                char* nullable processed = NULL;
                int hr = evil_history_pre_process(sh, line, 1, &processed);
                free(line);
                if (hr == -2)
                        continue;
                if (hr < 0) {
                        sb_free(&pending);
                        sb_init(&pending);
                        continue;
                }
                line = processed ? processed : xstrdup("");
                sb_puts(&pending, line);
                sb_putc(&pending, '\n');
                free(line);
                /* completeness check with a scratch parser */
                arena a;
                arena_init(&a);
                parser p;
                parser_init_at(&p, &a, pending.s, pending.len, 1, sh->shopts.extglob, NULL);
                p.no_error_output = 1; /* completeness probe */
                p.local_src.eof = 0;   /* fetch side: the REPL can read another line */
                p.posix = sh->opts.posix;
                parser_enable_alias(&p, sh->shopts.expand_aliases, sh_alias_lookup);
                p.braceexpand = sh->opts.braceexpand;
                p.shell_braceexpand = sh->opts.braceexpand;
                command* nullable c = parse_script(&p);
                int incomplete = parser_needs_more(&p);
                arena_destroy(&a);
                if (incomplete)
                        continue;
                if (!c) {
                        sh_exec_text(sh, pending.s);
                        sb_free(&pending);
                        sb_init(&pending);
                        continue;
                }
                if (shell_option_on(sh, "history"))
                        evil_history_add_command(sh, pending.s, 0);
                evil_prompt_print_ps0(sh);
                sh->sess.cmd_number++;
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
 * BASH_ENV/ENV for non-interactive/posix shells */
static char* nonnull tilde_expand_path(shell* nonnull sh, const char* nonnull path)
{
        if (path[0] != '~' || (path[1] && path[1] != '/')) {
                if (path[0] == '~' && path[1] && path[1] != '/') {
                        const char* nonnull slash = strchr(path, '/');
                        size_t n = slash ? (size_t)(slash - path - 1) : strlen(path + 1);
                        char* nonnull user = xstrndup(path + 1, n);
                        struct passwd* nullable pw = getpwnam(user);
                        if (pw) {
                                strbuf b;
                                sb_init(&b);
                                sb_puts(&b, pw->pw_dir);
                                if (slash)
                                        sb_puts(&b, slash);
                                free(user);
                                return sb_finish(&b);
                        }
                        free(user);
                }
                return xstrdup(path);
        }
        const char* nullable home = var_get_str(sh->scope, "HOME");
        struct passwd* nullable pw = NULL;
        if (!home || !*home) {
                pw = getpwuid(getuid());
                home = pw ? pw->pw_dir : "";
        }
        strbuf b;
        sb_init(&b);
        sb_puts(&b, home);
        if (path[1])
                sb_puts(&b, path + 1);
        return sb_finish(&b);
}

/* maybe_execute_file semantics: return 1 sourced, 0 not found, -1 error */
static int maybe_execute_file(shell* nonnull sh, const char* nonnull raw)
{
        char* nonnull path = tilde_expand_path(sh, raw);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
                int e = errno;
                if (e != ENOENT)
                        warnx_("%s: %s", path, strerror(e));
                free(path);
                return e == ENOENT ? 0 : -1;
        }
        struct stat st;
        if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {
                close(fd);
                warnx_("%s: is a directory", path);
                free(path);
                return -1;
        }
        close(fd);
        (void)sh_source(sh, path, 0, NULL);
        free(path);
        return 1;
}

static void execute_env_file(shell* nonnull sh, const char* nullable env_file)
{
        if (!env_file || !*env_file)
                return;
        char* nonnull fn = expand_to_string(sh, env_file);
        if (*fn)
                (void)maybe_execute_file(sh, fn);
        free(fn);
}

static void execute_profile_file(shell* nonnull sh, int act_like_sh)
{
        if (*EVIL_SYSTEM_PROFILE)
                (void)maybe_execute_file(sh, EVIL_SYSTEM_PROFILE);
        if (act_like_sh) {
                (void)maybe_execute_file(sh, "~/.profile");
        } else if (maybe_execute_file(sh, "~/.bash_profile") == 0 &&
                   maybe_execute_file(sh, "~/.bash_login") == 0) {
                (void)maybe_execute_file(sh, "~/.profile");
        }
}

static void execute_bashrc_file(shell* nonnull sh, const char* nullable rcfile)
{
        if (*EVIL_SYSTEM_RCFILE)
                (void)maybe_execute_file(sh, EVIL_SYSTEM_RCFILE);
        if (rcfile) {
                (void)maybe_execute_file(sh, rcfile);
                return;
        }
        /* evil-specific rc takes precedence over .bashrc */
        const char* nullable home = var_get_str(sh->scope, "HOME");
        if (home && *home) {
                strbuf b;
                sb_init(&b);
                sb_printf(&b, "%s/.evilrc", home);
                char* nonnull ev = sb_finish(&b);
                int ok = file_readable(ev);
                if (ok)
                        (void)maybe_execute_file(sh, ev);
                free(ev);
                if (ok)
                        return;
        }
        (void)maybe_execute_file(sh, "~/.bashrc");
}

static void run_startup_files(shell* nonnull sh, int login, int interactive, int norc, int noprofile,
                              const char* nullable rcfile, int act_like_sh, int su_shell,
                              int privileged)
{
        int posix = sh->opts.posix;
        int sourced_env = 0;
        int sourced_login = 0;
        if (login && posix == 0) {
                if (!noprofile)
                        execute_profile_file(sh, act_like_sh);
                sourced_login = 1;
        }
        if (!interactive) {
                if (su_shell && login)
                        return;
                if (posix == 0 && act_like_sh == 0 && privileged == 0 && sourced_env++ == 0)
                        execute_env_file(sh, var_get_str(sh->scope, "BASH_ENV"));
                return;
        }
        if (posix == 0) {
                if (login && sourced_login++ == 0) {
                        if (!noprofile)
                                execute_profile_file(sh, act_like_sh);
                }
                if (act_like_sh == 0 && !norc && !login)
                        execute_bashrc_file(sh, rcfile);
                else if (act_like_sh && privileged == 0 && sourced_env++ == 0)
                        execute_env_file(sh, var_get_str(sh->scope, "ENV"));
        } else if (interactive && privileged == 0 && sourced_env++ == 0) {
                execute_env_file(sh, var_get_str(sh->scope, "ENV"));
        }
}

static char* nonnull login_argv0(const char* nonnull name, int login)
{
        if (!login || name[0] == '-')
                return xstrdup(name);
        size_t n = strlen(name);
        char* nonnull s = xmalloc(n + 2);
        s[0] = '-';
        memcpy(s + 1, name, n + 1);
        return s;
}

int main(int argc, char* nullable* nonnull argv)
{
        setlocale(LC_ALL, "");
        shell sh;
        shell_init(&sh, environ);
        if (getenv("POSIXLY_CORRECT"))
                sh.opts.posix = 1;

        const char* nonnull inv0 = argv[0] ? argv[0] : "evil";
        const char* nullable slash = strrchr(inv0, '/');
        const char* nonnull base = slash ? slash + 1 : inv0;
        int cmd_string = 0, force_stdin = 0, interactive = 0;
        int login = inv0[0] == '-';
        const char* nonnull shell_base = (login && base[0] == '-') ? base + 1 : base;
        int act_like_sh = !strcmp(shell_base, "sh");
        int su_shell = !strcmp(shell_base, "su");
        int rbash = !strcmp(shell_base, "rbash");
        sh.opts.restricted = sh.opts.restricted || rbash;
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
                        sh.cf.argv0 = login_argv0(argv[0], login);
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
                sh.cf.argv0 = login_argv0(inv0, login);
                sh.cf.argv = &argv[i];
                sh.cf.argc = argc - i;
        }

        {
                var* nonnull bs = var_set(sh.scope, "BASH_SOURCE");
                bs->attrs |= V_ARRAY | V_NOASSIGN;
                bs->assigned = 1;
                var* nonnull bl = var_set(sh.scope, "BASH_LINENO");
                bl->attrs |= V_ARRAY | V_NOASSIGN;
                bl->assigned = 1;
                var* nonnull ac = var_set(sh.scope, "BASH_ARGC");
                ac->attrs |= V_ARRAY | V_NOASSIGN;
                ac->assigned = 1;
                var* nonnull av = var_set(sh.scope, "BASH_ARGV");
                av->attrs |= V_ARRAY | V_NOASSIGN;
                av->assigned = 1;
                var* nonnull fn = var_set(sh.scope, "FUNCNAME");
                fn->attrs |= V_ARRAY | V_NOASSIGN;
                fn->assigned = 0;
        }
        if (sh.shopts.extdebug)
                sh_args_init(&sh); /* BASH_ARGC/BASH_ARGV main frame */
        if (!interactive && !cmd_string && (force_stdin || i >= argc) && isatty(0))
                interactive = 1;
        sh.sess.interactive = interactive;
        sh.sess.login = login;
        shopt_set_by_name(&sh, "login_shell", login);
        shopt_set_by_name(&sh, "restricted_shell", sh.opts.restricted);
        if (cmd_string)
                sh.ps.mode_c = 1;
        if (force_stdin)
                sh.ps.mode_s = 1;
        if (interactive && !shell_option_on(&sh, "emacs") && !shell_option_on(&sh, "vi"))
                setopt_set_by_name(&sh, "emacs", 1);
        if (interactive) {
                setopt_set_by_name(&sh, "history", 1);
                setopt_set_by_name(&sh, "histexpand", 1);
        }
        /* bash: posix non-interactive shells also expand aliases */
        if (interactive || sh.opts.posix)
                sh.shopts.expand_aliases = 1;
        if (!interactive) {
                var_remove(sh.globals, "PS1");
                var_remove(sh.globals, "PS2");
        } else if (!var_find(sh.globals, "PS1")) {
                /* bash only gives PS1 a default in interactive shells */
                var* nonnull ps1 = var_create(sh.globals, "PS1");
                ps1->value = xstrdup("\\s-\\v\\$ ");
        }
        if (sh.opts.posix) {
                var* nonnull pc = var_set(sh.scope, "POSIXLY_CORRECT");
                free(pc->value);
                pc->value = xstrdup("y");
        }
        int startup_monitor = interactive && sh.opts.monitor == 0 ? 1 : sh.opts.monitor;
        int old_errexit = sh.opts.errexit;
        int old_restricted = sh.opts.restricted;
        int privileged = shell_option_on(&sh, "privileged");
        int running_setuid = getuid() != geteuid() || getgid() != getegid();
        if (!sh.opts.noexec && !running_setuid) {
                sh.opts.errexit = 0;
                sh.opts.monitor = 0;
                sh.sess.job_control = 0;
                sh.opts.restricted = 0;
                if (interactive) {
                        evil_history_preinit(&sh);
                        evil_readline_init();
                        if (evil_readline_get_editing_mode())
                                setopt_set_by_name(&sh, "vi", 1);
                        else
                                setopt_set_by_name(&sh, "emacs", 1);
                }
                run_startup_files(&sh, login, interactive, norc, noprofile, rcfile,
                                  act_like_sh, su_shell, privileged);
                sh.opts.monitor = startup_monitor;
                sh.sess.job_control = startup_monitor;
                sh.opts.errexit = (sh.opts.errexit != 0) + old_errexit;
                sh.opts.restricted = old_restricted;
        } else {
                sh.opts.monitor = startup_monitor;
                sh.sess.job_control = startup_monitor;
        }
        sh_job_init_control(&sh);
        if (act_like_sh) {
                sh.opts.posix = 1;
                var* nonnull pc = var_set(sh.scope, "POSIXLY_CORRECT");
                free(pc->value);
                pc->value = xstrdup("y");
        }
        if (interactive)
                evil_history_init(&sh);

        int status = 0;
        if (cmd_string) {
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
                struct stat sst;
                if (fstat(fd, &sst) == 0 && S_ISDIR(sst.st_mode)) {
                        warnx_("%s: Is a directory", argv[i]);
                        close(fd);
                        free(script_file);
                        return 126;
                }
                int seekable = lseek(fd, 0, SEEK_CUR) >= 0;
                unsigned char probe[512];
                ssize_t m = read(fd, probe, sizeof(probe));
                if (m < 0)
                        m = 0;
                int is_binary =
                    m > 0 && ((m >= 4 && probe[0] == 0x7f && !strncmp((char*)probe + 1, "ELF", 3)) ||
                              memchr(probe, 0, (size_t)m) != NULL);
                if (is_binary) {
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
                        input_push_string(&sh.ps.input, (char*)probe, (size_t)m);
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
        exn_frame f = {0};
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
        if (sh.sess.interactive)
                evil_history_save(&sh);
        if (sh.sess.interactive && sh.sess.login && sh.shopts.huponexit)
                sh_job_hangup_all(&sh);
        shell_shutdown();
        fflush(NULL);
        return status;
}
