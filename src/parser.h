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

void parser_init(parser *p, arena *a, const char *input, size_t len);
command *parse_script(parser *p);
const char *parser_error(parser *p);

#endif
