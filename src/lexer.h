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
        /* reserved words: only classified where a mask asks for them */
        TOK_IF = 1ull << 27,
        TOK_THEN = 1ull << 28,
        TOK_ELSE = 1ull << 29,
        TOK_ELIF = 1ull << 30,
        TOK_FI = 1ull << 31,
        TOK_CASE = 1ull << 32,
        TOK_ESAC = 1ull << 33,
        TOK_FOR = 1ull << 34,
        TOK_SELECT = 1ull << 35,
        TOK_WHILE = 1ull << 36,
        TOK_UNTIL = 1ull << 37,
        TOK_DO = 1ull << 38,
        TOK_DONE = 1ull << 39,
        TOK_IN = 1ull << 40,
        TOK_FUNCTION = 1ull << 41,
        TOK_TIME = 1ull << 42,
        TOK_COPROC = 1ull << 43,
        TOK_LBRACE = 1ull << 44,
        TOK_RBRACE = 1ull << 45,
        TOK_COND_START = 1ull << 46, /* [[ */
        TOK_COND_END = 1ull << 47,   /* ]] */
        TOK_BANG = 1ull << 48,       /* ! */
        TOK_LEX_ERROR = 1ull << 49,  /* unterminated quote or substitution */
} token_type;

/* a set of tokens, built by OR-ing token_type values */
typedef uint64_t token_mask;

/* every token allowed */
#define TOK_ALL (~(token_mask)0)

/* all reserved words as a group */
#define TOK_KEYWORDS                                                           \
        ((token_mask)(TOK_IF | TOK_THEN | TOK_ELSE | TOK_ELIF | TOK_FI |       \
                      TOK_CASE | TOK_ESAC | TOK_FOR | TOK_SELECT | TOK_WHILE | \
                      TOK_UNTIL | TOK_DO | TOK_DONE | TOK_IN | TOK_FUNCTION |  \
                      TOK_TIME | TOK_COPROC | TOK_LBRACE | TOK_RBRACE |        \
                      TOK_COND_START | TOK_COND_END | TOK_BANG))

/* default masks: keywords stay plain WORDs until a construct opts in */
#define TOK_DEFAULT (TOK_ALL & ~TOK_KEYWORDS)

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
        int hd_incomplete;   /* a heredoc body hit end of input: more may come */
        int funsub_mode;     /* inside \${ command; }: leading '}' is its own word */
        int no_comment;      /* inside [[ ]]: '#' is an ordinary word char */
        int extglob;         /* shopt extglob: ?( *( +( @( !( are word parts */
        token_type last_tok; /* previous token in the stream (0 = none) */
        int error;           /* unterminated construct in the last word */

        /* optional parser hook: returns the absolute offset just past the
         * matching `)' of a `$(` at `start', or 0 when it cannot tell. */
        void* owner;
        size_t (*scan_cmdsub)(void* owner, size_t start);
        size_t (*scan_funsub)(void* owner, size_t start);
        /* returns 1 when the word was alias-expanded: the lexer restarts
         * at the (rewritten) current position */
        int (*alias_check)(void* owner, size_t start, size_t end, int quoted);
} lexer;

void lexer_init(lexer* nonnull lx, arena* nonnull a, const char* nonnull input, size_t len);
/* lexer_mask: tokens the caller accepts; term_mask: tokens that end the
 * current construct. A token only needs to be in their union. */
token lexer_next(lexer* nonnull lx, token_mask lexer_mask, token_mask term_mask);
/* text of a reserved-word token, NULL for other tokens */
const char* nullable token_keyword_text(token_type t);
/* compare a raw span against a reserved word (ignores \\<newline>) */
int keyword_span_matches(const char* nonnull text, size_t len, const char* nonnull kw);
/* completed heredoc bodies (in order), consumed by parser */
char* nullable lexer_pop_heredoc(lexer* nonnull lx);
int lexer_has_heredocs(lexer* nonnull lx);

#endif
