// vim: set sw=8 ts=8 et:
#ifndef SH_EXPAND_H
#define SH_EXPAND_H

#include "shell.h"

#define XF_SPLIT 0x01
#define XF_GLOB 0x02
#define XF_TILDE 0x04
#define XF_ASSIGN 0x08
#define XF_CASE 0x10

/* structured variants: use the compiled word IR when present */
void expand_word_ir(shell* nonnull sh, const word* nullable w, int flags, strvec* nonnull out);
char* nonnull expand_word_to_string_ir(shell* nonnull sh, const word* nullable w);
char* nonnull expand_pattern(shell* nonnull sh, const char* nonnull text,
                             unsigned char* nonnull* nonnull qmask);
char* nonnull expand_pattern_word(shell* nonnull sh, const word* nullable w,
                                  unsigned char* nonnull* nonnull qmask);
char* nonnull expand_assignment_value(shell* nonnull sh, const char* nonnull rhs);
char* nonnull expand_to_string(shell* nonnull sh, const char* nonnull text);
char* nonnull expand_arith_string(shell* nonnull sh, const char* nonnull text);
/* expand a parse-time arithmetic word IR with Q_ARITH protection */
char* nonnull expand_arith_word(shell* nonnull sh, const struct word* nullable w);

/* does TEXT need the word-expansion pass before being used as arithmetic?
 * a plain expression can go straight to arith_eval. */
int expand_text_needs_pass(const char* nonnull text);
/* assign value to name or name[sub], following namerefs; 0 on success */
int assign_name_value(shell* nonnull sh, const char* nonnull name_with_sub, const char* nonnull value);
/* plain shell identifier: [_A-Za-z][_A-Za-z0-9]* */
int sh_is_valid_name(const char* nullable s);
/* expand and evaluate an indexed array subscript; 0 ok, 1 arith error,
 * 2 empty/invalid subscript */
int sh_eval_subscript(shell* nonnull sh, const char* nullable sub, intmax_t* nonnull out);
/* expand bash prompt escapes (\u \h \w \$ ...), shared by PS1 and ${x@P} */
char* nonnull sh_prompt_expand(shell* nonnull sh, const char* nonnull s);
/* LINE_EDITING enables readline invisible-width markers for \\[ and \\] */
char* nonnull sh_prompt_expand_ex(shell* nonnull sh, const char* nonnull s, int line_editing);

/* type definitions */
typedef struct xfield {
        char* nullable s;
        unsigned char* nullable q;
        size_t len;
        size_t cap;
        int has_quoted;
        int has_glob;
} xfield;

typedef struct xfields {
        xfield* nullable v;
        size_t len;
        size_t cap;
        arena* nonnull a;
} xfields;

typedef struct pval {
        char* nonnull* nullable v;
        intmax_t* nullable idx; /* index of each element (arrays) */
        int indexed;            /* idx carries array indices */
        size_t n;
        size_t cap;
        arena* nullable a; /* scratch arena: contents are never freed */
} pval;

typedef struct expctx {
        shell* nonnull sh;
        xfields* nonnull xf;
        int in_dq;
        int depth;
        int tilde_next;
        int assign_mode;
        int no_procsub;
        int force_dq;  /* every part is treated as quoted (inside "${...}") */
        int oparg;     /* expanding a ${x:-word} operand: literals may split */
        int split;     /* command word will undergo field splitting */
        int case_word; /* expanding the word of a case statement */
        int arith_protect; /* Q_ARITH: protect expansion results for arithmetic/subscripts */
} expctx;

typedef struct {
        const char* nonnull p;
        size_t n;
} sw_piece;

#endif
