// vim: set sw=8 ts=8 et:
#ifndef SH_COND_H
#define SH_COND_H

#include "shell.h"

/* Evaluate the text of a [[ ... ]] expression. Returns truth value.
 * Kept as the fallback for expressions the parser could not build. */
int cond_eval(shell* nonnull sh, const char* nonnull text);

/* Parse a [[ ... ]] expression starting at START (just past `[[`) and
 * ending before END. On success sets *NEXT just past the closing `]]`.
 * Returns NULL on a syntax error and points *ERR at the offending token. */
cond_node* nullable cond_parse(arena* nonnull a, const char* nonnull start,
                               const char* nonnull end, int extglob,
                               const char** nonnull next, const char** nonnull err);

/* Evaluate a parsed [[ ]] IR. Returns 0/1, or 2 after a regex error. */
int cond_eval_node(shell* nonnull sh, cond_node* nonnull n);

#endif
