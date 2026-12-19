#include "exec.h"

#include "parser.h"

#include <locale.h>

#if defined(HAVE_READLINE)
#include <readline/history.h>
#include <readline/readline.h>
#endif

static char *read_fd_all(int fd)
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

static char *read_file(const char *path)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		warnx_("%s: %s", path, strerror(errno));
		return NULL;
	}
	char *text = read_fd_all(fd);
	close(fd);
	return text;
}

static int run_top(shell *sh, const char *text, int resume_top_level)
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

static char *expand_prompt(shell *sh, const char *ps)
{
	strbuf b;
	sb_init(&b);
	char host[256] = "";
	gethostname(host, sizeof(host));
	for (const char *p = ps; *p; p++) {
		if (*p != '\\' || !p[1]) {
			sb_putc(&b, *p);
			continue;
		}
		p++;
		switch (*p) {
		case 'u': {
			const char *u = var_get_str(sh->scope, "USER");
			if (!u) {
				struct passwd *pw = getpwuid(getuid());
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
				char *dot = strchr(h, '.');
				if (dot)
					*dot = 0;
			}
			sb_puts(&b, h);
			break;
		}
		case 'w':
		case 'W': {
			const char *pwd = var_get_str(sh->scope, "PWD");
			if (!pwd)
				pwd = ".";
			const char *home = var_get_str(sh->scope, "HOME");
			strbuf tmp;
			sb_init(&tmp);
			if (home && *home && !strncmp(pwd, home, strlen(home)))
				sb_printf(&tmp, "~%s", pwd + strlen(home));
			else
				sb_puts(&tmp, pwd);
			char *full = sb_finish(&tmp);
			if (*p == 'W') {
				char *slash = strrchr(full, '/');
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
			sb_puts(&b, "evsh");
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

static int repl(shell *sh)
{
	strbuf pending;
	sb_init(&pending);
	int status = 0;
#if defined(HAVE_READLINE)
	using_history();
#endif
	for (;;) {
		const char *raw = pending.len ? var_get_str(sh->scope, "PS2")
					     : var_get_str(sh->scope, "PS1");
		if (!raw)
			raw = pending.len ? "> " : "$ ";
		char *prompt = expand_prompt(sh, raw);
#if defined(HAVE_READLINE)
		char *line = readline(prompt);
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
		char *line = NULL;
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
		parser_init(&p, &a, pending.s, pending.len);
		command *c = parse_script(&p);
		int incomplete = (!c && p.incomplete);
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

int main(int argc, char **argv)
{
	setlocale(LC_ALL, "");
	shell sh;
	shell_init(&sh, environ);

	int cmd_string = 0, force_stdin = 0, interactive = 0;
	const char *command = NULL;
	int i = 1;
	while (i < argc && argv[i][0] == '-' && argv[i][1]) {
		char *a = argv[i];
		if (!strcmp(a, "--")) {
			i++;
			break;
		}
		if (!strcmp(a, "-c")) {
			if (i + 1 >= argc) {
				fprintf(stderr, "evsh: -c: option requires an argument\n");
				return 2;
			}
			cmd_string = 1;
			command = argv[i + 1];
			i += 2;
			break;
		}
		if (!strcmp(a, "-o") || !strcmp(a, "+o")) {
			if (i + 1 < argc) {
				char *sargv[3] = { (char *)"set", a, argv[i + 1] };
				sh_run_builtin_argv(&sh, 3, sargv);
				i += 2;
			} else {
				i++;
			}
			continue;
		}
		for (char *q = a + 1; *q; q++) {
			switch (*q) {
			case 'e': sh.opt_errexit = 1; break;
			case 'u': sh.opt_nounset = 1; break;
			case 'x': sh.opt_xtrace = 1; break;
			case 'v': sh.opt_verbose = 1; break;
			case 'f': sh.opt_noglob = 1; break;
			case 'n': sh.opt_noexec = 1; break;
			case 'i': interactive = 1; break;
			case 's': force_stdin = 1; break;
			case 'c':
				break;
			default:
				break;
			}
		}
		i++;
	}

	if (cmd_string) {
		if (i < argc) {
			sh.argv0 = xstrdup(argv[i]);
			sh.argv = &argv[i + 1];
			sh.argc = argc - i - 1;
		} else {
			sh.argv0 = xstrdup("evsh");
			sh.argv = NULL;
			sh.argc = 0;
		}
	} else if (!force_stdin && i < argc) {
		sh.argv0 = xstrdup(argv[i]);
		sh.argv = &argv[i + 1];
		sh.argc = argc - i - 1;
		var *bs = var_set(sh.scope, "BASH_SOURCE");
		bs->attrs |= V_ARRAY;
		var_array_set(bs, 0, argv[i]);
	} else {
		sh.argv0 = xstrdup("evsh");
		sh.argv = NULL;
		sh.argc = 0;
	}

	if (!interactive && !cmd_string && (force_stdin || i >= argc) && isatty(0))
		interactive = 1;
	sh.interactive = interactive;

	int status = 0;
	if (cmd_string) {
		status = run_top(&sh, command, 0);
	} else if (!force_stdin && i < argc) {
		char *text = read_file(argv[i]);
		if (!text)
			return 127;
		status = run_top(&sh, text, 1);
		free(text);
	} else if (interactive) {
		status = repl(&sh);
	} else {
		char *text = read_fd_all(0);
		status = run_top(&sh, text, 1);
		free(text);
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
