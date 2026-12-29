// vim: set sw=8 ts=8 et:
#ifndef SH_BRACE_H
#define SH_BRACE_H

#include "util.h"

#define BR_ALIGN 8
#define BR_TEXT_CHUNK (64 * 1024)

enum { BT_NONE = 0,
       BT_COMMA = 1,
       BT_SEQ = 2 };

typedef struct brace_piece {
        const char* nonnull p;
        size_t len;
        unsigned has_nested : 1;
        unsigned nul : 1; /* p is an arena string already NUL-terminated at len */
} BRACE_PIECE_T;

typedef struct brace_res {
        BRACE_PIECE_T* nonnull v;
        size_t n;
} BRACE_RES_T;

typedef struct brace_list {
        BRACE_RES_T* nonnull v;
        size_t n;
} BRACE_LIST_T;

/* Strict span of a WORD-embedded main-syntax construct (already parsed by
 * the parser boundary scan). Brace expansion treats it as atomic. */
typedef struct brace_span {
        size_t start;
        size_t end;
} brace_span;

typedef struct brace_ctx {
        arena* nonnull ast;
        int overflow;              /* a generated group could not be represented */
        const char* nullable root; /* original text for span offset lookup */
        const brace_span* nullable spans;
        size_t nspans;
        int depth;
} BRACE_CTX_T;

typedef struct gob {
        const char* nonnull s;
        size_t n;
        size_t i;
        int level;  /* `{` nesting */
        int commas; /* seen `,` or `..` -> pairing allowed (braces.c:648) */
        int quoted; /* 0 / '"' / '\'' / '`' */
        int pass_next;
        int btype;
        int opaque_depth;
        const BRACE_CTX_T* nullable ctx;
        size_t base; /* offset of s in ctx->root */
} GOB_T;

typedef struct br_sink {
        char* nullable cur;
        size_t left;
} BR_SINK_T;

typedef struct seqspec {
        int numeric;
        long long from;
        unsigned long long delta;
        unsigned long long ucnt;
        size_t width;
} SEQSPEC_T;

/* Brace expansion, ported from legacy sh-dev brace11 (segment list,
 * bash brace_gobbler semantics).
 *
 * Returns an array of NUL-terminated strings allocated in `a`.
 * *n_out >= 1 normally; it can be 0 when every candidate is empty
 * (e.g. `{,}`), matching bash's word layer.
 */
char* nonnull* nonnull brace_expand(arena* nonnull a, const char* nonnull text, size_t len,
                                    size_t* nonnull n_out);
/* Same, with a strict protection table from the parser boundary scan. */
char* nonnull* nonnull brace_expand_ex(arena* nonnull a, const char* nonnull text, size_t len,
                                       const brace_span* nullable spans, size_t nspans,
                                       size_t* nonnull n_out);

#endif
