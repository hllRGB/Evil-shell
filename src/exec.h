#ifndef SH_EXEC_H
#define SH_EXEC_H

#include "shell.h"

void shell_init(shell *sh, char **envp);
int exec_command(shell *sh, command *c);
int sh_exec_text(shell *sh, const char *text);
int sh_run_argv(shell *sh, int argc, char **argv, int bypass_functions);
int sh_run_builtin_argv(shell *sh, int argc, char **argv);
char *sh_cmd_substitute(shell *sh, const char *text);
int sh_source(shell *sh, const char *path, int argc, char **argv);
void sh_run_exit_trap(shell *sh);
void sh_run_pending_traps(shell *sh);
void sh_set_trap(shell *sh, int sig, const char *action);
const char *sh_get_trap(shell *sh, int sig);
int sh_is_special_builtin(const char *name);
func_entry *sh_find_function(shell *sh, const char *name);
void sh_unset_function(shell *sh, const char *name);
int sh_parse_and_exec(shell *sh, const char *text, int interactive_mode);
int sh_exec_replace(shell *sh, int argc, char **argv);
void sh_throw(shell *sh, int kind, int code, int count) NORETURN;
int sh_redirect_depth(void);
void sh_unwind_redirects(int depth);

#endif
