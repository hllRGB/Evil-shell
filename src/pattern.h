// vim: set sw=8 ts=8 et:
#ifndef SH_PATTERN_H
#define SH_PATTERN_H

#include "util.h"

/* type definitions */
enum unit_kind { U_LIT,
                 U_ANY,
                 U_STAR,
                 U_BRACKET };

#define FPAT_INLINE 64

typedef struct pat {
        const char* nonnull s;
        const unsigned char* nonnull q;
        size_t len;
} pat;

typedef struct {
        enum unit_kind kind;
        size_t off;  /* pattern offset */
        size_t lit;  /* U_LIT: offset in cp->lit */
        size_t nlit; /* U_LIT: literal bytes */
        size_t nch;  /* U_LIT: subject characters consumed */
        unsigned char br_ascii[32]; /* U_BRACKET: ASCII match bitmap */
} unit;

typedef struct sh_pat {
        pat p;
        int extglob;
        int plain_literal;
        int has_star;
        int has_extglob;
        int units; /* 0 = not compiled, 1 = ok, -1 = unsupported */
        unit* nonnull u;
        size_t nu;
        char* nonnull lit;
        /* short patterns live on the stack: no heap traffic per match */
        unit u_in[FPAT_INLINE];
        char lit_in[FPAT_INLINE + 1];
} sh_pat;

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

/* compiled pattern reused across subjects */
void sh_pat_init(sh_pat* nonnull cp, const char* nonnull pat,
                 const unsigned char* nonnull qmask, int extglob);
void sh_pat_free(sh_pat* nonnull cp);
int sh_pat_match(sh_pat* nonnull cp, const char* nonnull str);
int sh_pat_match_n(sh_pat* nonnull cp, const char* nonnull str, size_t n);
size_t sh_pat_prefix_len(sh_pat* nonnull cp, const char* nonnull str, size_t n, int longest);
size_t sh_pat_suffix_start(sh_pat* nonnull cp, const char* nonnull str, size_t n, int longest);
void sh_pat_longest_all(sh_pat* nonnull cp, const char* nonnull str, size_t n,
                        const size_t* nullable bd, size_t nb, size_t* nonnull ends);

#endif
