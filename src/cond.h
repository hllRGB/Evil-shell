// vim: set sw=8 ts=8 et:
#ifndef SH_COND_H
#define SH_COND_H

#include "shell.h"

/* Evaluate the text of a [[ ... ]] expression. Returns truth value. */
int cond_eval(shell* nonnull sh, const char* nonnull text);

#endif
