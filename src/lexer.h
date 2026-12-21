// vim: set sw=8 ts=8 et:
#ifndef SH_LEXER_H
#define SH_LEXER_H

#include "util.h"

/* one bit per token: masks are plain ORs of these values.
 * TOK_NONE is the only zero value and the terminator of token arrays. */
typedef enum {
        TOK_NONE = 0,
        TOK_EOF = 1u << 0,
        TOK_NEWLINE = 1u << 1,
        TOK_WORD = 1u << 2,
        TOK_IO_NUMBER = 1u << 3,
        TOK_SEMI = 1u << 4,     /* ; */
        TOK_AMP = 1u << 5,      /* & */
        TOK_AND_AND = 1u << 6,  /* && */
        TOK_OR_OR = 1u << 7,    /* || */
        TOK_PIPE = 1u << 8,     /* | */
        TOK_PIPE_AMP = 1u << 9, /* |& */
        TOK_LPAREN = 1u << 10,
        TOK_RPAREN = 1u << 11,
        TOK_LESS = 1u << 12,       /* < */
        TOK_GREAT = 1u << 13,      /* > */
        TOK_DLESS = 1u << 14,      /* << */
        TOK_DGREAT = 1u << 15,     /* >> */
        TOK_LESSAND = 1u << 16,    /* <& */
        TOK_GREATAND = 1u << 17,   /* >& */
        TOK_LESSGREAT = 1u << 18,  /* <> */
        TOK_DLESSDASH = 1u << 19,  /* <<- */
        TOK_TLESS = 1u << 20,      /* <<< */
        TOK_CLOBBER = 1u << 21,    /* >| */
        TOK_AMP_GREAT = 1u << 22,  /* &> */
        TOK_AMP_DGREAT = 1u << 23, /* &>> */
        TOK_DSEMI = 1u << 24,      /* ;; */
        TOK_SEMI_AND = 1u << 25,   /* ;& */
        TOK_DSEMI_AND = 1u << 26,  /* ;;& */
} token_type;

/* a set of tokens, built by OR-ing token_type values */
typedef uint64_t token_mask;

/* every token allowed (the default until a construct narrows it) */
#define TOK_ALL (~(token_mask)0)

typedef struct token {
        token_type type;
        char* text; /* WORD / IO_NUMBER raw text (arena) */
        size_t start;
        size_t end;
        int line;
        int quoted; /* WORD contains quote or backslash */
} token;

typedef struct heredoc_spec {
        char* delim; /* quote-removed delimiter (arena) */
        int quoted;  /* delimiter was quoted -> no expansion */
        int strip;   /* <<- */
        char* body;  /* raw body (arena), filled at newline */
} heredoc_spec;

typedef struct lexer {
        arena* a;
        const char* input;
        size_t len;
        size_t pos;
        int line;
        size_t line_pos;

        heredoc_spec* hd;
        size_t hd_len;
        size_t hd_cap;
        char** hd_bodies;
        size_t hd_bodies_len;
        size_t hd_bodies_cap;
        size_t hd_bodies_taken;

        int expect_hd;
        int expect_hd_strip;
        int funsub_mode; /* inside \${ command; }: leading '}' is its own word */
        int no_comment;  /* inside [[ ]]: '#' is an ordinary word char */
        int extglob;     /* shopt extglob: ?( *( +( @( !( are word parts */

        /* optional parser hook: returns the absolute offset just past the
         * matching `)' of a `$(` at `start', or 0 when it cannot tell. */
        void* owner;
        size_t (*scan_cmdsub)(void* owner, size_t start);
        size_t (*scan_funsub)(void* owner, size_t start);
} lexer;

void lexer_init(lexer* nonnull lx, arena* nonnull a, const char* nonnull input, size_t len);
/* lexer_mask: tokens the caller accepts; term_mask: tokens that end the
 * current construct. A token only needs to be in their union. */
token lexer_next(lexer* nonnull lx, token_mask lexer_mask, token_mask term_mask);
/* completed heredoc bodies (in order), consumed by parser */
char* nullable lexer_pop_heredoc(lexer* nonnull lx);
int lexer_has_heredocs(lexer* nonnull lx);

#endif
