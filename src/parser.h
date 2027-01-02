// vim: set sw=8 ts=8 et:
#ifndef SH_PARSER_H
#define SH_PARSER_H

#include "ast.h"

/* ================= tokens ================= */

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

/* a nested substitution parsed once during the boundary scan: the AST lives
 * in the shared sub_table, the ref maps a span of the token text to it */
typedef struct sub_ref {
        size_t start;  /* offset in the token text */
        size_t end;    /* one past the closing ')' or '}' */
        size_t index;  /* entry in sub_table */
        unsigned kind; /* 0 cmdsub, 1 procsub in, 2 procsub out, 3 funsub */
} sub_ref;

typedef struct token {
        token_type type;
        char* nullable text; /* WORD / IO_NUMBER raw text (arena) */
        size_t start;
        size_t end;
        int line;
        int quoted;             /* WORD contains quote or backslash */
        sub_ref* nullable subs; /* scanned substitutions inside text */
        size_t nsubs;
} token;

typedef struct heredoc_spec {
        char* nonnull delim; /* quote-removed delimiter (arena) */
        int quoted;          /* delimiter was quoted -> no expansion */
        int strip;           /* <<- */
        int line;            /* line of the delimiter word (EOF warning) */
        char* nullable body; /* raw body (arena), filled at newline */
} heredoc_spec;

/* ================= lexer ================= */

/* Growable input shared by a parser and its nested sub-parsers.
 * All positions are indices into S: pointers into it never outlive a
 * fetch (which may reallocate). FETCH appends more text and returns 1,
 * or returns 0 at end of input. */
typedef struct parse_input {
        char* nullable s;
        size_t len;
        size_t cap;
        arena* nullable a; /* allocate growth here; NULL = xrealloc */
        int (*nullable fetch)(struct parse_input* nonnull pi, void* nonnull ctx);
        void* nullable ctx;
        unsigned id; /* buffer identity for cached scope ranges (0 = unset) */
        int eof;     /* fetch reported no more input (fixed buffers start exhausted) */
} parse_input;

/* heredoc collection state: pending delimiters and the bodies read for them */
typedef struct heredoc_state {
        heredoc_spec* nullable specs;
        size_t n, cap;
        char* nonnull* nullable bodies;
        size_t bn, bcap;
        size_t taken;   /* bodies handed to the parser */
        int expect;     /* the next word is a heredoc delimiter */
        int strip;      /* <<- */
} heredoc_state;

typedef struct lexer {
        arena* nonnull a;
        parse_input* nonnull src; /* shared input buffer */
        size_t start;             /* offset of this slice in src->s */
        size_t len;               /* slice length: [0, len) is valid */
        size_t pos;
        int line;
        size_t line_pos;

        heredoc_state hd; /* pending delimiters and gathered bodies */

        int funsub_mode;     /* inside \${ command; }: leading '}' is its own word */
        int no_comment;      /* inside [[ ]]: '#' is an ordinary word char */
        int extglob;         /* shopt extglob: ?( *( +( @( !( are word parts */
        token_type last_tok; /* previous token in the stream (0 = none) */
        int error;           /* unterminated construct in the last word */

        struct parser* nullable owner;
        /* returns 1 when the word was alias-expanded: the lexer restarts
         * at the (rewritten) current position */
        int (*nullable alias_check)(struct parser* nullable owner, size_t start, size_t end,
                                    int quoted);
} lexer;

/* ================= parser ================= */

/* ASTs of nested substitutions parsed while scanning word boundaries.
 * Owned by the outermost parse and shared with all nested parsers; the
 * token refs index into it so each substitution is parsed exactly once. */
/* a cached substitution region in the current input buffer: kept across a
 * speculative rollback (ast is cleared then) so later scans can skip the
 * structure without reparsing (design-intent §8.1 / execution-plan §2.5) */
typedef struct sub_scope {
        unsigned src_id;   /* parse_input.id of the buffer the range is in */
        size_t start, end; /* offsets in that buffer */
        unsigned kind;     /* 0 cmdsub, 1 procsub in, 2 procsub out, 3 funsub */
        command* nullable ast;
        arena_checkpoint ast_at; /* arena watermark when ast was last filled */
} sub_scope;

typedef struct sub_table {
        command * nullable * nullable v;
        size_t n, cap;
        sub_scope* nullable scopes;
        size_t nscopes, scopes_cap;
} sub_table;

/* free the heap tables inside a sub_table (callers own the struct) */
void sub_table_destroy(sub_table* nonnull st);

/* stable classification of a parse failure */
typedef enum {
        PERR_NONE = 0,
        PERR_SYNTAX,           /* generic grammar error */
        PERR_UNEXPECTED_TOKEN, /* token not allowed here */
        PERR_EXPECTED_TOKEN,   /* a specific token/keyword was required */
        PERR_UNTERMINATED,     /* quote/substitution/construct at EOF */
        PERR_COND,             /* [[ ]] expression */
        PERR_ARITH,            /* (( )) / $(( )) */
        PERR_NESTING,          /* EVIL_NEST_MAX */
        PERR_REDIRECT,         /* redirection target */
        PERR_HEREDOC,          /* heredoc collection */
        PERR_ARRAY_ASSIGN,     /* malformed compound array assignment */
} parse_error_kind;

typedef struct parse_error {
        parse_error_kind kind;
        size_t start, end; /* byte range in the parser input */
        int line, column;
        char msg[512];
} parse_error;

/* one alias expansion being read: the name blocks recursion until the
 * inserted text is consumed */
typedef struct alias_exp {
        char* nonnull name;
        size_t end; /* offset just past the inserted text */
        int expand_next;
} alias_exp;

/* flat offset -> original offset: each entry replaces one inserted span.
 * Entries are non-overlapping and ordered by flat_start; text inserted
 * inside an existing span extends that entry instead of adding one. */
typedef struct alias_edit {
        size_t flat_start, flat_end;
        size_t orig_start, orig_end;
} alias_edit;

/* alias expansion state: the table view, the position gate and the stack of
 * inserted texts with their flat -> original offset map */
typedef struct alias_state {
        int enabled;
        const char* nullable (*nullable lookup)(const char* nonnull name);
        int next;         /* next word is alias-eligible (trailing space) */
        int after_redir;  /* a redirection just ended in a redirect list */
        int after_assign; /* last word was an assignment prefix */
        int redir_list;   /* a simple command may still start with a redirect */
        int casepat;      /* reading a case pattern: aliases are off */
        alias_exp* nullable stack;
        size_t n;
        size_t cap;
        alias_edit* nullable edits;
        size_t edit_n;
        size_t edit_cap;
} alias_state;

typedef struct parser {
        arena* nonnull a;
        parse_input local_src; /* borrowed view used by parser_init_at */
        lexer lx;
        token tok;
        token peeked;
        int have_peek;
        jmp_buf jb;
        jmp_buf* nonnull jb_cur; /* current error target (usually &jb) */
        parse_error err;
        int no_error_output;   /* speculative parse: record, do not print */
        int braceexpand;       /* brace expansion at this parser level */
        int shell_braceexpand; /* brace expansion option for nested parsers */
        redirect * nullable * nullable hdq;
        size_t hdq_len;
        size_t hdq_cap;
        int depth;                     /* current compound nesting */
        int word_depth;                /* nested word compilation depth */
        int nest_max;                  /* EVIL_NEST_MAX, default 5000 */
        int subst_term;                /* close char of the enclosing $( )/${ ; } (0 = none) */
        int need_more;                 /* parser hit end of available input mid-construct */
        int posix;                     /* posix mode: reserved words take precedence over aliases */
        token_mask lexer_mask;         /* tokens the caller accepts */
        token_mask term_mask;          /* tokens that end the current construct */
        sub_table* nullable subs;      /* shared, owned by the outermost parse */
        sub_ref* nullable sub_pending; /* refs collected for the current word */
        size_t sub_npending, sub_pending_cap;

        /* alias expansion */
        alias_state al;
        size_t consumed;      /* original bytes consumed by the last parse_one */
        size_t consumed_flat; /* same point in the (spliced) lexer buffer */
        size_t read_ahead;    /* bytes the lexer read past the current token (heredoc bodies) */
} parser;

/* append N bytes to the shared input (fetch callbacks use this) */
int parse_input_append(parse_input* nonnull pi, const char* nonnull data, size_t n);
/* P7: whether more input could complete the parse — the parser only records
 * that it stopped at the end of available input (NEED_MORE), and the fetch
 * layer decides via parse_input.eof whether more can actually arrive. */
int parser_needs_more(const parser* nonnull p);
/* enable alias expansion (the lookup is a read-only view of the table);
 * re-reads the first token, which was lexed before this call */
void parser_enable_alias(parser* nonnull p, int expand,
                         const char* nullable (*nullable lookup)(const char* nonnull name));
/* is there unconsumed alias text? the same parser must continue then */
int parser_alias_pending(const parser* nonnull p);
/* base_line: line number of the first input line (eval inherits the caller's);
 * extglob: shopt extglob state for word scanning */
void parser_init_at(parser* nonnull p, arena* nonnull a, const char* nonnull input,
                    size_t len, int base_line, int extglob, sub_table* nullable subs);
/* init on a slice [START, src->len) of a shared, fetchable input */
void parser_init_pi(parser* nonnull p, arena* nonnull a, parse_input* nonnull src,
                    size_t start, int base_line, int extglob, sub_table* nullable subs);
command* nullable parse_script(parser* nonnull p);
/* parse one line's worth of commands (a compound may span lines) */
command* nullable parse_one(parser* nonnull p);
const char* nonnull parser_error(const parser* nonnull p);

/* word compilation flags (brace already handled by the caller) */
#define WCF_PROCSUB 0x01       /* allow <( ) >( ) */
#define WCF_TILDE 0x02         /* tilde expansion at word start */
#define WCF_ASSIGN 0x04        /* tilde also after ':' and '=' */
#define WCF_PARAM_ARG 0x08     /* inside ${...}: backslash stays literal unless quoting a special char */
#define WCF_REPL 0x10          /* ${x/pat/rep}: keep \\& and \\\\ for the replacement */
#define WCF_HEREDOC 0x20       /* heredoc body: double-quote-like, no quote syntax */
#define WCF_PARAM_DQWORD 0x40  /* ${...} word arg (not a pattern) inside double quotes */
#define WCF_LIKELY_ASSIGN 0x80 /* plain word shaped like NAME=...: bash does internal tilde */
#define WCF_ARITH 0x100        /* arithmetic string: double-quote escapes, single quotes literal */

/* compile a runtime string (no brace expansion) into word IR. Returns NULL
 * and sets *ok = 0 on a syntax error. */
word* nullable parser_compile_string_word(arena* nonnull a, const char* nonnull text,
                                          size_t len, int extglob, int shell_braceexpand,
                                          int flags, int* nonnull ok);
/* parse the RHS `(...)` of an array compound assignment into value words */
word_list* nullable parser_parse_array_rhs(arena* nonnull a, const char* nonnull rhs,
                                           size_t len, int extglob, int* nonnull ok);
/* type definitions */
typedef struct cwctx {
        parser* nonnull p;
        word* nonnull w;
        word_part * nullable * nonnull tail;
        strbuf lit;
        int lit_quoted;
        int in_dq;
        int flags;
        int tilde_next;
        int assign_eq_seen;
        int tilde_eq_next;
        int rec; /* compile_range recursion depth */
        const char* nonnull wbase; /* the text being compiled */
        size_t wlen;
        sub_ref* nullable subs; /* refs of the current token mapped into wbase */
        size_t nsubs;
        size_t sub_i;    /* next unconsumed ref */
        size_t sub_base; /* wbase offset inside the token text, SIZE_MAX = none */
        unsigned src_id; /* parse_input id of the token's source buffer */
        size_t src_base; /* absolute buffer offset of wbase, SIZE_MAX = unknown */
} cwctx;

typedef token_mask stopset;

#if EVIL_ENABLE_DEBUG
/* debug AST printer (EVIL_DUMP_AST), implemented in astdump.c */
void ast_dump(const command* nullable c, FILE* nonnull out);
#endif

#endif
