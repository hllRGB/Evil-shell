#ifndef SH_PARSER_H
#define SH_PARSER_H

#include "ast.h"
#include "lexer.h"

typedef struct parser {
	arena *a;
	lexer lx;
	token tok;
	token peeked;
	int have_peek;
	jmp_buf jb;
	char error[512];
	int incomplete;
	int line;
	redirect **hdq;
	size_t hdq_len;
	size_t hdq_cap;
	const char *input;
	size_t len;
} parser;

void parser_init(parser *nonnull p, arena *nonnull a, const char *nonnull input, size_t len);
command *nullable parse_script(parser *nonnull p);
const char *nonnull parser_error(parser *nonnull p);

#endif
