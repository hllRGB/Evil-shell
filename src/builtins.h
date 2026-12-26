// vim: set sw=8 ts=8 et:
#ifndef SH_BUILTINS_H
#define SH_BUILTINS_H

#include "shell.h"

typedef struct builtin {
        const char* nonnull name;
        int (*nonnull fn)(shell* nonnull sh, int argc, char* nullable* nonnull argv);
        int special;
} builtin;

const builtin* nullable find_builtin(const shell* nonnull sh, const char* nonnull name);
/* append all enabled shopt option names (for $BASHOPTS) */
void shopt_all(const shell* nonnull sh, strvec* nonnull out);
/* enable bash's default shopt options (called from shell_init) */
void shopt_init_defaults(shell* nonnull sh);
/* apply options by name (for inherited BASHOPTS/SHELLOPTS) */
void shopt_set_by_name(shell* nonnull sh, const char* nonnull name, int on);
void setopt_set_by_name(shell* nonnull sh, const char* nonnull name, int on);
/* enabled set -o options, alphabetical (for $SHELLOPTS) */
void setopt_all(shell* nonnull sh, strvec* nonnull out);
/* state of one set -o option (unknown names are off) */
int shell_option_on(shell* nonnull sh, const char* nonnull name);
/* shared [[ ]]/test unary operators -v, -o, -R; -1 for others */
int shell_unary_special(shell* nonnull sh, const char* nonnull op,
                        const char* nonnull arg, int* nullable error);

/* an assignment to DIRSTACK updates the directory stack */
void sh_dirstack_from_array(shell* nonnull sh);
/* refresh DIRSTACK from PWD and the directory stack */
void sh_dirstack_sync(shell* nonnull sh);

/* read-only alias table lookup for the parser */
const char* nullable sh_alias_lookup(const char* nonnull name);

/* getopts internal state, saved around function calls with local OPTIND */
getopts_state sh_getopts_save(const shell* nonnull sh);
void sh_getopts_restore(shell* nonnull sh, getopts_state gs);

/* cache of reaped child statuses, so `wait PID' can be repeated */
int sh_reaped_lookup(const shell* nonnull sh, pid_t pid, int* nonnull st);
void sh_reaped_add(shell* nonnull sh, pid_t pid, int st);
/* set -b: print changed job statuses asynchronously before the next prompt */
void sh_jobs_notify(shell* nonnull sh);

#endif
