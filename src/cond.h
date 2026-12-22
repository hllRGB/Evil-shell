// vim: set sw=8 ts=8 et:
#ifndef SH_COND_H
#define SH_COND_H

#include "shell.h"

/* Evaluate the text of a [[ ... ]] expression. Returns truth value.
 * Kept as the fallback for expressions the parser could not build. */
int cond_eval(shell* nonnull sh, const char* nonnull text);

/* Parse [[ ... ]] text into IR. Returns NULL on a syntax error; the
 * caller keeps the text for the runtime fallback. */
cond_node* nullable cond_parse(arena* nonnull a, const char* nonnull text, int extglob);

/* Evaluate a parsed [[ ]] IR. Returns 0/1, or 2 after a regex error. */
int cond_eval_node(shell* nonnull sh, cond_node* nonnull n);

#endif
