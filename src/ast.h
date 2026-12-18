#ifndef SH_AST_H
#define SH_AST_H

#include "util.h"

typedef struct word {
	char *text;	       /* raw text, quotes preserved */
	struct word *alt_next; /* brace-expanded alternatives (parse time) */
} word;

typedef struct word_list {
	word *w;
	struct word_list *next;
} word_list;

typedef enum {
	REDIR_IN,	/* < */
	REDIR_OUT,	/* > */
	REDIR_APPEND,	/* >> */
	REDIR_RDWR,	/* <> */
	REDIR_DUP_IN,	/* <& */
	REDIR_DUP_OUT,	/* >& */
	REDIR_HEREDOC,	/* << / <<- */
	REDIR_HERESTR,	/* <<< */
	REDIR_CLOBBER,	/* >| */
	REDIR_OUT_ERR,	/* &> */
	REDIR_APPEND_ERR, /* &>> */
} redir_type;

typedef struct redirect {
	redir_type type;
	int fd;		 /* explicit fd or -1 */
	word *target;	 /* file/dup/heredoc delimiter */
	char *hdoc_body; /* raw heredoc body (parser fills) */
	int hdoc_expand;
	struct redirect *next;
} redirect;

typedef enum { ELEM_WORD, ELEM_REDIR, ELEM_ARRAY } elem_type;

typedef struct elem {
	elem_type type;
	union {
		word *w;
		redirect *r;
		struct {
			char *name;
			int append;
			word_list *values;
		} arr;
	} u;
	struct elem *next;
} elem;

typedef enum {
	CMD_SIMPLE,
	CMD_PIPELINE,
	CMD_ANDOR,
	CMD_LIST,
	CMD_SUBSHELL,
	CMD_GROUP,
	CMD_IF,
	CMD_WHILE,
	CMD_UNTIL,
	CMD_FOR,
	CMD_SELECT,
	CMD_CASE,
	CMD_FUNCTION,
	CMD_ARITH,
	CMD_COND,
	CMD_NEGATE,
	CMD_TIME,
	CMD_COPROC,
} cmd_type;

typedef enum { CONN_SEMI, CONN_AMP, CONN_NEWLINE } conn_type;
typedef enum { ANDOR_AND, ANDOR_OR } andor_type;

typedef struct case_clause {
	word_list *patterns;
	struct command *body;
	int term; /* 0 ;;  1 ;&  2 ;;& */
	struct case_clause *next;
} case_clause;

typedef struct command command;

struct command {
	cmd_type type;
	int line;
	redirect *redirs; /* compound command redirections */
	union {
		struct {
			elem *elems;
		} simple;
		struct {
			command **cmds;
			int n;
			unsigned char *pipe_amp; /* n-1 flags */
			int negate;
		} pipeline;
		struct {
			command *left;
			command *right;
			andor_type op;
		} andor;
		struct {
			command *left;
			command *right;
			conn_type conn;
		} list;
		struct {
			command *sub;
		} group;
		struct {
			command *cond;
			command *then_part;
			command *else_part;
		} if_cmd;
		struct {
			command *cond;
			command *body;
		} loop;
		struct {
			char *var;
			word_list *words;
			int has_in;
			int arith;
			char *arith_init;
			char *arith_cond;
			char *arith_step;
			command *body;
		} for_cmd;
		struct {
			word *word;
			case_clause *clauses;
		} case_cmd;
		struct {
			char *name;
			command *body;
		} func;
		struct {
			char *text;
		} arith;
		struct {
			char *text;
		} cond;
		struct {
			command *cmd;
		} negate;
		struct {
			command *cmd;
			int posix;
		} time_cmd;
		struct {
			char *name;
			command *body;
		} coproc;
	} u;
};

#endif
