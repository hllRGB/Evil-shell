// vim: set sw=8 ts=8 et:
#ifndef SH_AST_H
#define SH_AST_H

#include "util.h"

typedef struct word {
        char* text;                  /* raw text, quotes preserved */
        struct word* alt_next;       /* brace-expanded alternatives (parse time) */
        struct word_part* parts;     /* compiled word IR */
        struct word* assign_rhs;     /* compiled RHS for a prefix assignment */
        unsigned explicit_empty : 1; /* "" / '' produced an empty field */
} word;

/* ---- word IR (compiled at parse time) ---- */

typedef enum {
        WE_LITERAL,  /* literal text (quoted bit carries provenance) */
        WE_PARAM,    /* ${...} / $name: inner text between the braces */
        WE_ARITH,    /* $((...)): inner text */
        WE_CMDSUB,   /* $(...): child AST */
        WE_BACKTICK, /* `...`: child AST */
        WE_PROCSUB,  /* <(...) / >(...): child AST */
        WE_ANSI_C,   /* $'...': decoded text, always quoted */
        WE_TILDE,    /* ~ / ~user */
        WE_RAW,      /* fallback: raw text expanded by the runtime scanner */
} we_type;

typedef struct word_part {
        struct word_part* next;
        we_type type;
        unsigned quoted : 1; /* produced inside double quotes */
        unsigned nofork : 1; /* \${| cmd; }: run in the current shell */
        union {
                struct {
                        char* text;
                        size_t len;
                } lit;
                struct {
                        char* text; /* ${...} inner text (or name for $x) */
                        size_t len;
                        char* name;      /* parsed variable name */
                        char* sub;       /* raw subscript or NULL */
                        size_t op_start; /* operator offset in text */
                        size_t arg_start;
                        struct word* argword;  /* compiled operator argument */
                        struct word* replword; /* compiled replacement (/ ops) */
                        unsigned length : 1;   /* ${#...} */
                        unsigned indirect : 1; /* ${!...} */
                } param;
                struct {
                        char* text; /* $((...)) inner text */
                        size_t len;
                } arith;
                struct {
                        struct command* ast;
                } cmdsub;
                struct {
                        int direction; /* 0 = <  1 = > */
                        struct command* ast;
                } procsub;
                struct {
                        char* text; /* already decoded */
                } ansi_c;
                struct {
                        char* text; /* "~" or "~user" */
                } tilde;
                struct {
                        char* text;
                        size_t len;
                } raw;
        } u;
} word_part;

typedef struct word_list {
        word* w;
        struct word_list* next;
} word_list;

/* ---- [[ ]] IR (parsed at parse time, evaluated at run time) ---- */

typedef enum {
        COND_AND,    /* chain of children, short-circuit */
        COND_OR,     /* chain of children, short-circuit */
        COND_NOT,    /* ! child */
        COND_WORD,   /* plain operand: true when non-empty */
        COND_UNARY,  /* -f arg, -z arg, ... */
        COND_BINARY, /* lhs op rhs: string/pattern/regex/arith/file */
} cond_type;

typedef struct cond_node {
        cond_type type;
        union {
                struct {
                        struct cond_node** v;
                        size_t n;
                } chain;
                struct {
                        struct cond_node* kid;
                } not_;
                struct {
                        char* text; /* raw operand, quotes preserved */
                } word;
                struct {
                        char* op;
                        char* arg;
                } unary;
                struct {
                        char* lhs;
                        char* op;
                        char* rhs;
                } binary;
        } u;
} cond_node;

typedef enum {
        REDIR_IN,         /* < */
        REDIR_OUT,        /* > */
        REDIR_APPEND,     /* >> */
        REDIR_RDWR,       /* <> */
        REDIR_DUP_IN,     /* <& */
        REDIR_DUP_OUT,    /* >& */
        REDIR_HEREDOC,    /* << / <<- */
        REDIR_HERESTR,    /* <<< */
        REDIR_CLOBBER,    /* >| */
        REDIR_OUT_ERR,    /* &> */
        REDIR_APPEND_ERR, /* &>> */
} redir_type;

typedef struct redirect {
        redir_type type;
        int fd;          /* explicit fd or -1 */
        char* fd_var;    /* {varname}> : allocate fd and assign it */
        word* target;    /* file/dup/heredoc delimiter */
        char* hdoc_body; /* raw heredoc body (parser fills) */
        int hdoc_expand;
        struct redirect* next;
} redirect;

typedef enum { ELEM_WORD,
               ELEM_REDIR,
               ELEM_ARRAY } elem_type;

typedef struct elem {
        elem_type type;
        union {
                word* w;
                redirect* r;
                struct {
                        char* name;
                        int append;
                        word_list* values;
                } arr;
        } u;
        struct elem* next;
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

typedef enum { CONN_SEMI,
               CONN_AMP,
               CONN_NEWLINE } conn_type;
typedef enum { ANDOR_AND,
               ANDOR_OR } andor_type;

typedef struct case_clause {
        word_list* patterns;
        struct command* body;
        int term; /* 0 ;;  1 ;&  2 ;;& */
        struct case_clause* next;
} case_clause;

typedef struct command command;

struct command {
        cmd_type type;
        int line;
        unsigned top_list : 1;  /* direct child of the script's top-level list */
        unsigned assign_ok : 1; /* literal command word is an assignment builtin */
        redirect* redirs;       /* compound command redirections */
        union {
                struct {
                        elem* elems;
                } simple;
                struct {
                        command** cmds;
                        int n;
                        unsigned char* pipe_amp; /* n-1 flags */
                        int negate;
                } pipeline;
                struct {
                        command** cmds;
                        andor_type* ops; /* n-1 operators */
                        size_t n;
                } andor;
                struct {
                        command** cmds;
                        conn_type* conns; /* n connectors (the last may be &) */
                        size_t n;
                } list;
                struct {
                        command* sub;
                } group;
                struct {
                        command* cond;
                        command* then_part;
                        command* else_part;
                } if_cmd;
                struct {
                        command* cond;
                        command* body;
                } loop;
                struct {
                        char* var;
                        word_list* words;
                        int has_in;
                        int arith;
                        char* arith_init;
                        char* arith_cond;
                        char* arith_step;
                        command* body;
                } for_cmd;
                struct {
                        word* word;
                        case_clause* clauses;
                } case_cmd;
                struct {
                        char* name;
                        command* body;
                        char* src_text;  /* original definition text (arena) */
                        char* body_text; /* original body text (arena) */
                } func;
                struct {
                        char* text;
                } arith;
                struct {
                        char* text;      /* raw text (fallback / display) */
                        cond_node* expr; /* parsed IR, NULL when malformed */
                } cond;
                struct {
                        command* cmd;
                } negate;
                struct {
                        command* cmd;
                        int posix;
                } time_cmd;
                struct {
                        char* name;
                        command* body;
                } coproc;
        } u;
};

#endif
