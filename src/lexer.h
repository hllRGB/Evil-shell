// vim: set sw=8 ts=8 et:
#ifndef SH_LEXER_H
#define SH_LEXER_H

#include "util.h"

typedef enum {
        TOK_EOF = 0,
        TOK_NEWLINE,
        TOK_WORD,
        TOK_IO_NUMBER,
        TOK_SEMI,     /* ; */
        TOK_AMP,      /* & */
        TOK_AND_AND,  /* && */
        TOK_OR_OR,    /* || */
        TOK_PIPE,     /* | */
        TOK_PIPE_AMP, /* |& */
        TOK_LPAREN,
        TOK_RPAREN,
        TOK_LESS,       /* < */
        TOK_GREAT,      /* > */
        TOK_DLESS,      /* << */
        TOK_DGREAT,     /* >> */
        TOK_LESSAND,    /* <& */
        TOK_GREATAND,   /* >& */
        TOK_LESSGREAT,  /* <> */
        TOK_DLESSDASH,  /* <<- */
        TOK_TLESS,      /* <<< */
        TOK_CLOBBER,    /* >| */
        TOK_AMP_GREAT,  /* &> */
        TOK_AMP_DGREAT, /* &>> */
        TOK_DSEMI,      /* ;; */
        TOK_SEMI_AND,   /* ;& */
        TOK_DSEMI_AND,  /* ;;& */
} token_type;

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
token lexer_next(lexer* nonnull lx);
/* completed heredoc bodies (in order), consumed by parser */
char* nullable lexer_pop_heredoc(lexer* nonnull lx);
int lexer_has_heredocs(lexer* nonnull lx);

#endif
