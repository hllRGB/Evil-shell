// vim: set sw=8 ts=8 et:
#ifndef SH_ARITH_H
#define SH_ARITH_H

#include "shell.h"

/* Evaluate a bash arithmetic expression. *err set to 1 on error. */
intmax_t arith_eval(shell* nonnull sh, const char* nonnull expr, int* nullable err);

#endif
