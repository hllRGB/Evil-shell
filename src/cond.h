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

/* type definitions */
typedef struct cctx {
        const char* nonnull p;
        const char* nonnull end;

        int type;
        const char* nonnull ts;
        const char* nonnull te;

        int nl; /* a newline was skipped before the current token */
        int regex_next;
        int pattern_next;
        int extglob;                  /* parse-time shopt extglob */
        int no_comment;               /* opt out of '#' comments */
        int cond_mode;                /* a bare ]] token ends the expression */
        int hit_end;                  /* the last CT_END came from physical EOF, not ]] */
        cond_word_fn nonnull compile; /* raw operand -> word IR */
        void* nullable owner;
        int error;        /* regex error: [[ ]] returns 2 */
        int syntax_error; /* malformed [[ ]] expression: fatal */
        int depth;        /* parse recursion depth */
} cctx;

typedef struct nodevec {
        cond_node * nonnull * nullable v;
        size_t n;
        size_t cap;
} nodevec;

typedef struct ectx {
        shell* nonnull sh;
        int error;
} ectx;

#endif
