// vim: set sw=8 ts=8 et:
#ifndef SH_COND_H
#define SH_COND_H

#include "shell.h"

/* Compile one raw operand into word IR (provided by the parser). */
typedef word* nullable (*cond_word_fn)(void* nullable owner, const char* nonnull s, size_t n);

/* Parse a [[ ... ]] expression starting at START (just past `[[`) and
 * ending before END. On success sets *NEXT just past the closing `]]`.
 * Returns NULL on a syntax error and points *ERR at the offending token. */
cond_node* nullable cond_parse(arena* nonnull a, const char* nonnull start,
                               const char* nonnull end, int extglob, int no_comment,
                               cond_word_fn nonnull compile, void* nullable owner,
                               const char* nonnull* nonnull next,
                               const char* nonnull* nonnull err);

/* Evaluate a parsed [[ ]] IR. Returns 0/1, or 2 after a regex error. */
int cond_eval_node(shell* nonnull sh, const cond_node* nonnull n);

#endif
