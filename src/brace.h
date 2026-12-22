// vim: set sw=8 ts=8 et:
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
char* nonnull* nonnull brace_expand(arena* nonnull a, const char* nonnull text, size_t len,
                                    size_t* nonnull n_out);

#endif
