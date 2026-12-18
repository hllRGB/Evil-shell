#ifndef SH_COND_H
#define SH_COND_H

#include "shell.h"

/* Evaluate the text of a [[ ... ]] expression. Returns truth value. */
int cond_eval(shell *sh, const char *text);

#endif
