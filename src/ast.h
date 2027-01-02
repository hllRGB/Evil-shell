// vim: set sw=8 ts=8 et:
#ifndef SH_AST_H
#define SH_AST_H

#include "util.h"

typedef struct word {
        char* nonnull text;               /* raw text, quotes preserved */
        struct word* nullable alt_next;   /* brace-expanded alternatives (parse time) */
        struct word_part* nullable parts; /* compiled word IR */
        struct word* nullable assign_rhs; /* compiled RHS for a prefix assignment */
        unsigned explicit_empty : 1;      /* "" / '' produced an empty field */
        unsigned no_split : 1;            /* eval/let compound assignment word */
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
} we_type;

typedef enum {
        POP_NONE,
        POP_BAD,
        POP_DEFAULT,
        POP_DEFAULT_COLON,
        POP_ASSIGN,
        POP_ASSIGN_COLON,
        POP_ERROR,
        POP_ERROR_COLON,
        POP_ALT,
        POP_ALT_COLON,
        POP_STRIP_PREFIX,
        POP_STRIP_PREFIX_LONG,
        POP_STRIP_SUFFIX,
        POP_STRIP_SUFFIX_LONG,
        POP_SUBST,
        POP_SUBST_ALL,
        POP_SUBST_PREFIX,
        POP_SUBST_SUFFIX,
        POP_SLICE,
        POP_UPPER_1,
        POP_UPPER_ALL,
        POP_LOWER_1,
        POP_LOWER_ALL,
        POP_AT_TRANSFORM,
        POP_NAMES_AT,
        POP_NAMES_STAR,
} param_op;

typedef struct param_subst {
        struct word* nullable pat;
        struct word* nullable repl;
} param_subst;

typedef struct param_slice {
        char* nonnull off;
        char* nullable len;
        struct word* nullable ir_off; /* parse-time arithmetic IR (WCF_ARITH) */
        struct word* nullable ir_len;
} param_slice;

typedef struct param {
        param_op op;
        unsigned has_sub : 1;
        unsigned length : 1;   /* ${#...} */
        unsigned indirect : 1; /* ${!...} */
        unsigned at_char : 8;  /* POP_AT_TRANSFORM letter */
        char* nonnull target;  /* "name" or packed "name\0sub" */
        union {
                struct word* nullable word;
                param_subst* nullable subst;
                param_slice* nullable slice;
        } u;
} param;

typedef struct word_part {
        struct word_part* nullable next;
        we_type type;
        unsigned quoted : 1; /* produced inside double quotes */
        unsigned nofork : 1; /* \${ cmd; } / \${| cmd; }: run in the current shell */
        unsigned valsub : 1; /* \${| cmd; }: the value is REPLY, not stdout */
        union {
                struct {
                        char* nonnull text;
                        size_t len;
                } lit;
                param param;
                struct {
                        char* nonnull text; /* $((...)) inner text */
                        size_t len;
                        struct word* nullable ir; /* parse-time word IR (WCF_ARITH) */
                } arith;
                struct {
                        struct command* nullable ast;
                } cmdsub;
                struct {
                        int direction; /* 0 = <  1 = > */
                        struct command* nullable ast;
                } procsub;
                struct {
                        char* nonnull text; /* already decoded */
                } ansi_c;
                struct {
                        char* nonnull text; /* "~" or "~user" */
                } tilde;
        } u;
} word_part;

typedef struct word_list {
        word* nonnull w;
        struct word_list* nullable next;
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
                        struct cond_node * nonnull * nonnull v;
                        size_t n;
                } chain;
                struct {
                        struct cond_node* nonnull kid;
                } not_;
                struct {
                        struct word* nonnull w; /* compiled operand */
                } word;
                struct {
                        char* nonnull op;
                        struct word* nonnull arg;
                } unary;
                struct {
                        struct word* nonnull lhs;
                        char* nonnull op;
                        struct word* nonnull rhs;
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
        int fd;                   /* explicit fd or -1 */
        char* nullable fd_var;    /* {varname}> : allocate fd and assign it */
        word* nonnull target;     /* file/dup/heredoc delimiter */
        char* nullable hdoc_body; /* raw heredoc body (parser fills) */
        word* nullable hdoc_ir;   /* compiled body (unquoted delimiter), may be NULL */
        char* nullable hdoc_err;  /* body could not be compiled: message */
        int hdoc_expand;
        struct redirect* nullable next;
} redirect;

typedef enum { ELEM_WORD,
               ELEM_ARRAY } elem_type;

typedef struct elem {
        elem_type type;
        union {
                word* nonnull w;
                struct {
                        char* nonnull name;
                        int append;
                        word_list* nullable values;
                } arr;
        } u;
        struct elem* nullable next;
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
        word_list* nonnull patterns;
        struct command* nullable body;
        int term; /* 0 ;;  1 ;&  2 ;;& */
        struct case_clause* nullable next;
} case_clause;

typedef struct word word;

typedef struct command command;

struct command {
        cmd_type type;
        int line;
        char* nullable src_text;   /* original text (async commands, for jobs) */
        unsigned top_list : 1;     /* direct child of the script's top-level list */
        unsigned assign_ok : 1;    /* literal command word is an assignment builtin */
        redirect* nullable redirs; /* compound command redirections */
        union {
                struct {
                        elem* nullable elems;
                } simple;
                struct {
                        command * nonnull * nonnull cmds;
                        int n;
                        unsigned char* nonnull pipe_amp; /* n-1 flags */
                        int negate;
                } pipeline;
                struct {
                        command * nonnull * nonnull cmds;
                        andor_type* nonnull ops; /* n-1 operators */
                        size_t n;
                } andor;
                struct {
                        command * nonnull * nonnull cmds;
                        conn_type* nonnull conns; /* n connectors (the last may be &) */
                        size_t n;
                } list;
                struct {
                        command* nullable sub;
                } group;
                struct {
                        command* nullable cond;
                        command* nullable then_part;
                        command* nullable else_part;
                } if_cmd;
                struct {
                        command* nonnull cond;
                        command* nonnull body;
                } loop;
                struct {
                        char* nullable var; /* NULL for arithmetic for */
                        word_list* nullable words;
                        int has_in;
                        int arith;
                        char* nullable arith_init;
                        char* nullable arith_cond;
                        char* nullable arith_step;
                        struct word* nullable arith_ir_init; /* parse-time IR (WCF_ARITH) */
                        struct word* nullable arith_ir_cond;
                        struct word* nullable arith_ir_step;
                        command* nullable body;
                } for_cmd;
                struct {
                        word* nonnull word;
                        case_clause* nullable clauses;
                } case_cmd;
                struct {
                        char* nonnull name;
                        command* nonnull body;
                        char* nonnull src_text;  /* original definition text (arena) */
                        char* nonnull body_text; /* original body text (arena) */
                } func;
                struct {
                        /* raw text on purpose: names resolve at eval time and
                         * their values are full expressions, so `a=3+1;
                         * $((a))' re-parses "3+1" and `a=b; b=a' recurses
                         * (depth-limited). only a pure-literal body could be
                         * folded at parse time */
                        char* nonnull text;
                        struct word* nullable ir; /* parse-time word IR (WCF_ARITH) */
                } arith;
                struct {
                        char* nonnull text;       /* raw text (fallback / display) */
                        cond_node* nullable expr; /* parsed IR, NULL when malformed */
                } cond;
                struct {
                        command* nullable cmd;
                } negate;
                struct {
                        command* nullable cmd;
                        int posix;
                } time_cmd;
                struct {
                        char* nonnull name;
                        command* nonnull body;
                } coproc;
        } u;
};

#endif
