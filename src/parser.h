// vim: set sw=8 ts=8 et:
#ifndef SH_PARSER_H
#define SH_PARSER_H

#include "ast.h"
#include "lexer.h"

typedef struct parser {
        arena* a;
        lexer lx;
        token tok;
        token peeked;
        int have_peek;
        jmp_buf jb;
        char error[512];
        int incomplete;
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
} parser;

void parser_init(parser* nonnull p, arena* nonnull a, const char* nonnull input, size_t len);
/* base_line: line number of the first input line (eval inherits the caller's);
 * extglob: shopt extglob state for word scanning */
void parser_init_at(parser* nonnull p, arena* nonnull a, const char* nonnull input,
                    size_t len, int base_line, int extglob);
command* nullable parse_script(parser* nonnull p);
const char* nonnull parser_error(parser* nonnull p);
/* debug AST printer (EVIL_DUMP_AST), implemented in astdump.c */
void ast_dump(command* nullable c, FILE* nonnull out);

#endif
