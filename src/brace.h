#ifndef SH_BRACE_H
#define SH_BRACE_H

#include "util.h"

/* Brace expansion, ported from legacy sh-dev brace11 (segment list,
 * bash brace_gobbler semantics).
 *
 * Returns an array of NUL-terminated strings allocated in `a`.
 * *n_out >= 1 normally; it can be 0 when every candidate is empty
 * (e.g. `{,}`), matching bash's word layer.
 */
char **brace_expand(arena *a, const char *text, size_t len, size_t *n_out);

#endif
