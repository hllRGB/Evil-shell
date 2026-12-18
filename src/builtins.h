#ifndef SH_BUILTINS_H
#define SH_BUILTINS_H

#include "shell.h"

typedef struct builtin {
	const char *name;
	int (*fn)(shell *sh, int argc, char **argv);
	int special;
} builtin;

const builtin *nullable find_builtin(const char *nonnull name);

#endif
