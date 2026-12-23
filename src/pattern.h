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

/* linear-time helpers for parameter expansion (extglob patterns fall back to
 * the recursive matcher). Lengths and offsets are in bytes. */
/* shortest or longest match against a prefix of str; prefix length, or SIZE_MAX */
size_t sh_match_prefix_len(const char* nonnull pat, const unsigned char* nonnull qmask,
                           const char* nonnull str, size_t n, int extglob, int longest);
/* shortest or longest match against a suffix of str; start offset, or SIZE_MAX */
size_t sh_match_suffix_start(const char* nonnull pat, const unsigned char* nonnull qmask,
                             const char* nonnull str, size_t n, int extglob, int longest);
/* ends[i] = largest boundary index e > i with an exact match of pat over
 * [bd[i], bd[e]), or SIZE_MAX; bd/nb are the character boundaries of str */
void sh_match_longest_all(const char* nonnull pat, const unsigned char* nonnull qmask,
                          const char* nonnull str, size_t n, const size_t* nonnull bd,
                          size_t nb, int extglob, size_t* nonnull ends);

#endif
