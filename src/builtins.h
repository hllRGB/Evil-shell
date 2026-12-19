#ifndef SH_BUILTINS_H
#define SH_BUILTINS_H

#include "shell.h"

typedef struct builtin {
	const char *name;
	int (*fn)(shell *sh, int argc, char **argv);
	int special;
} builtin;

const builtin *nullable find_builtin(const char *nonnull name);
/* append all enabled shopt option names (for $BASHOPTS) */
void shopt_all(shell *nonnull sh, strvec *nonnull out);
/* enable bash's default shopt options (called from shell_init) */
void shopt_init_defaults(void);

#endif
