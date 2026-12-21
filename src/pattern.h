// vim: set sw=8 ts=8 et:
#ifndef SH_PATTERN_H
#define SH_PATTERN_H

#include "util.h"

/* qmask[i] != 0 -> pat[i] is literal (was quoted).
 * Returns 1 if str matches the whole pattern. */
int sh_match(const char* nonnull pat, const unsigned char* nonnull qmask, const char* nonnull str);
int sh_match_extglob(const char* nonnull pat, const unsigned char* nonnull qmask, const char* nonnull str);
/* same, but the subject is only the first N bytes */
int sh_match_n(const char* nonnull pat, const unsigned char* nonnull qmask, const char* nonnull str,
               size_t n);
int sh_match_extglob_n(const char* nonnull pat, const unsigned char* nonnull qmask,
                       const char* nonnull str, size_t n);

#endif
