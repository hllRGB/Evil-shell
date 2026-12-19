#ifndef SH_EXEC_H
#define SH_EXEC_H

#include "shell.h"

void shell_init(shell *nonnull sh, char **nullable envp);
int exec_command(shell *nonnull sh, command *nullable c);
int sh_exec_text(shell *nonnull sh, const char *nonnull text);
int sh_run_argv(shell *nonnull sh, int argc, char **nullable argv, int bypass_functions);
int sh_run_builtin_argv(shell *nonnull sh, int argc, char **nullable argv);
char *nonnull sh_cmd_substitute(shell *nonnull sh, const char *nonnull text);
int sh_source(shell *nonnull sh, const char *nonnull path, int argc, char **nullable argv);
void sh_run_exit_trap(shell *nonnull sh);
void sh_run_pending_traps(shell *nonnull sh);
void sh_set_trap(shell *nonnull sh, int sig, const char *nullable action);
const char *nullable sh_get_trap(shell *nonnull sh, int sig);
int sh_is_special_builtin(const char *nonnull name);
func_entry *nullable sh_find_function(shell *nonnull sh, const char *nonnull name);
void sh_unset_function(shell *nonnull sh, const char *nonnull name);
int sh_parse_and_exec(shell *nonnull sh, const char *nonnull text, int interactive_mode);
/* top-level entry: reuses the shell's persistent arena (flush after use) */
int sh_exec_text_reuse(shell *nonnull sh, const char *nonnull text);
int sh_exec_replace(shell *nonnull sh, int argc, char **nullable argv);
void sh_throw(shell *nonnull sh, int kind, int code, int count) NORETURN;
int sh_redirect_depth(void);
void sh_unwind_redirects(int depth);

#endif
