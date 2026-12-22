// vim: set sw=8 ts=8 et:
#ifndef SH_PARSER_H
#define SH_PARSER_H

#include "ast.h"
#include "lexer.h"

/* results of parsing nested substitutions during boundary scans: the
 * compiled word reuses them instead of parsing the same text again.
 * Shared between nested parser instances. */
typedef struct sub_parse {
        const char* at;  /* absolute position of '$' or '<'/'>' */
        const char* end; /* one past the closing ')' */
        command* ast;
        unsigned kind; /* 0 cmdsub, 1 procsub in, 2 procsub out */
} sub_parse;

typedef struct sub_cache {
        sub_parse* v;
        size_t n;
        size_t cap;
        size_t* hash; /* index+1, open addressing */
        size_t hcap;
} sub_cache;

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
} parse_error_kind;

typedef enum {
        PSEV_ERROR = 1,
        PSEV_INCOMPLETE = 2, /* more input could fix it (interactive) */
} parse_error_severity;

typedef struct parse_error {
        parse_error_kind kind;
        parse_error_severity severity;
        size_t start, end; /* byte range in the parser input */
        int line, column;
        char msg[512];
} parse_error;

/* one alias expansion being read: the name blocks recursion until the
 * inserted text is consumed */
typedef struct alias_exp {
        char* name;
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

typedef struct parser {
        arena* a;
        lexer lx;
        token tok;
        token peeked;
        int have_peek;
        jmp_buf jb;
        parse_error err;
        int no_error_output; /* speculative parse: record, do not print */
        int line;
        int braceexpand;
        redirect** hdq;
        size_t hdq_len;
        size_t hdq_cap;
        const char* input;
        size_t len;
        int depth;             /* current compound nesting */
        int nest_max;          /* EVIL_NEST_MAX, default 5000 */
        token_mask lexer_mask; /* tokens the caller accepts */
        token_mask term_mask;  /* tokens that end the current construct */
        sub_cache* subs;       /* shared, owned by the outermost parse */

        /* alias expansion */
        int expand_aliases;
        const char* (*alias_lookup)(const char* name);
        int alias_next;        /* next word is alias-eligible (trailing space) */
        int alias_after_redir; /* a redirection just ended: a command word may follow */
        alias_exp* alias_stack;
        size_t alias_n;
        size_t alias_cap;
        alias_edit* alias_edits;
        size_t alias_edit_n;
        size_t alias_edit_cap;
        size_t consumed;   /* original bytes consumed by the last parse_one */
        size_t read_ahead; /* bytes the lexer read past the current token (heredoc bodies) */
} parser;

void parser_init(parser* nonnull p, arena* nonnull a, const char* nonnull input, size_t len);
/* enable alias expansion (the lookup is a read-only view of the table);
 * re-reads the first token, which was lexed before this call */
void parser_enable_alias(parser* nonnull p, int expand,
                         const char* (*nullable lookup)(const char* name));
/* is there unconsumed alias text? the same parser must continue then */
int parser_alias_pending(const parser* nonnull p);
/* base_line: line number of the first input line (eval inherits the caller's);
 * extglob: shopt extglob state for word scanning */
void parser_init_at(parser* nonnull p, arena* nonnull a, const char* nonnull input,
                    size_t len, int base_line, int extglob, sub_cache* nullable subs);
command* nullable parse_script(parser* nonnull p);
/* parse one line's worth of commands (a compound may span lines) */
command* nullable parse_one(parser* nonnull p);
const char* nonnull parser_error(parser* nonnull p);

/* word compilation flags (brace already handled by the caller) */
#define WCF_PROCSUB 0x01   /* allow <( ) >( ) */
#define WCF_TILDE 0x02     /* tilde expansion at word start */
#define WCF_ASSIGN 0x04    /* tilde also after ':' and '=' */
#define WCF_PARAM_ARG 0x08 /* inside ${...}: backslash stays literal unless quoting a special char */
#define WCF_REPL 0x10      /* ${x/pat/rep}: keep \\& and \\\\ for the replacement */
#define WCF_HEREDOC 0x20   /* heredoc body: double-quote-like, no quote syntax */

/* compile a runtime string (no brace expansion) into word IR. Returns NULL
 * and sets *ok = 0 on a syntax error. */
word* nullable parser_compile_string_word(arena* nonnull a, const char* nonnull text,
                                          size_t len, int extglob, int flags,
                                          int* nonnull ok);
/* debug AST printer (EVIL_DUMP_AST), implemented in astdump.c */
void ast_dump(command* nullable c, FILE* nonnull out);

#endif
