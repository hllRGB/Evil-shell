// vim: set sw=8 ts=8 et:
#ifndef SH_SHELL_H
#define SH_SHELL_H

#include "ast.h"
#include "input.h"
#include "var.h"

struct shell; /* forward: function-pointer fields name it before the typedef */

enum { EXN_NONE = 0,
       EXN_EXIT,
       EXN_RETURN,
       EXN_BREAK,
       EXN_CONTINUE,
       EXN_ERREXIT,
       EXN_FATAL,
       EXN_EXPAND, /* expansion error: discard the command (bash) */
       EXN_ARITH,
       EXN_ABORT };

typedef struct exn_frame {
        jmp_buf jb;
        struct exn_frame* nullable prev;
        int redir_depth; /* active redirect saves to unwind on catch */
        int exec_depth;  /* exec nesting at frame entry */
        int in_err_trap;
} exn_frame;

typedef struct func_entry {
        char* nonnull name;
        char* nullable source;      /* file where the function was defined */
        char* nullable source_text; /* original definition text (persistent copy) */
        char* nullable body_text;   /* original body text (for environment export) */
        command* nonnull body;
        redirect* nullable redirs;
        int line;  /* definition line */
        int attrs; /* V_READONLY, ... */
        struct func_entry* nullable next;
} func_entry;

typedef struct job {
        pid_t pid;
        pid_t pgid; /* process group (0 = same as pid) */
        int status;
        int done;
        int stopped;
        int nohup;                  /* disown -h: never send SIGHUP */
        char* nullable cmd;         /* rendered command text */
        char* nullable coproc_name; /* coprocess variable name, if any */
        struct job* nullable next;
} job;

/* cached command -> pathname (the `hash' builtin) */
typedef struct hashed_cmd {
        char* nonnull name;
        char* nonnull path;
        unsigned hits;
        struct hashed_cmd* nullable next;
} hashed_cmd;

static inline void job_free(job* nullable j)
{
        if (!j)
                return;
        free(j->cmd);
        free(j->coproc_name);
        free(j);
}

/* saved shell options for `local -' */
typedef struct sh_opt_save {
        int depth;
        int errexit, errtrace, nounset, xtrace, verbose, noglob, noexec;
        int allexport, monitor, notify, noclobber, physical, pipefail, onecmd, posix;
        struct sh_opt_save* nullable next;
} sh_opt_save;

/* set -o option state */
typedef struct shell_options {
        int errexit, nounset, xtrace, verbose, noglob;
        int restricted; /* -r: restricted shell */
        int braceexpand;
        int hashall;
        int noexec, allexport, posix, monitor, notify;
        int onecmd, noclobber, physical, errtrace, functrace;
        int pipefail;
} shell_options;

enum {
        TRAP_EXIT = 0,
        TRAP_ERR = -1,
        TRAP_DEBUG = -2,
        TRAP_RETURN = -3,
};

#define SH_MAX_SIG 64

typedef struct trap_entry {
        int sig;
        int set_depth; /* function depth when the trap was set */
        int reset;     /* inherited into a subshell but reset there */
        char* nullable action;
} trap_entry;

/* signal/trap state: saved and restored at command and subshell boundaries */
typedef struct trap_state {
        trap_entry traps[SH_MAX_SIG + 8];
        int ntrap_entries;
        volatile sig_atomic_t signal_pending[SH_MAX_SIG + 1];
        volatile sig_atomic_t signal_any; /* fast check: any pending signal */
        int in_trap;
        int in_err_trap; /* running the ERR trap: no recursion, errexit applies */
        volatile sig_atomic_t last_signal;
        volatile sig_atomic_t sigchld; /* a child died: reap at the next boundary */
        int exit_trap_armed; /* caught fatal signals to run EXIT trap */
        int in_exit_trap;
        int exit_trap_status; /* status that triggered the EXIT trap */
} trap_state;

/* reader/parser-facing shell state: the input stack, the line being
 * executed and the input mode. Saved/restored at command boundaries. */
typedef struct parser_state {
        input_source* nullable input; /* input source stack */
        int nest_max;                 /* EVIL_NEST_MAX */
        int mode_c;                   /* -c: command string */
        int mode_s;                   /* -s / stdin input */
        int script_mode;              /* running a script file (not -c/stdin) */
        const char* nullable script_path;
        int current_line;  /* line of the command being executed */
        int last_cmd_line; /* line of the last command that ran */
        int trap_lineno;   /* $LINENO inside a trap: the triggering line */
} parser_state;

/* per-command execution context: resources owned by the running command */
typedef struct exec_ctx {
        int* nullable procsub_fds; /* process-substitution fds */
        int procsub_n;
        int procsub_cap;
} exec_ctx;

/* a child that was reaped; `wait PID' can be repeated */
typedef struct reaped_child {
        int pid;
        int status;
} reaped_child;

/* job control state */
typedef struct job_state {
        job* nullable jobs;
        reaped_child* nullable reaped;
        int nreaped;
        int reaped_cap;
} job_state;

/* positional parameters and function/source call depths */
typedef struct call_frame {
        char* nullable argv0;
        char* nullable* nullable argv; /* positional parameters */
        int argc;
        char* nullable* nullable argv_alloc; /* owned base of argv (NULL when borrowed) */
        size_t argv_alloc_len;               /* entries in argv_alloc, including the NULL */
        char* nullable* nullable saved_argv;
        int saved_argc;
        int func_depth;
        int source_depth;
        const char* nullable funcname;
        int funcname_disabled; /* unset FUNCNAME: never repopulate (bash) */
        int main_frames;       /* FUNCNAME 'main' frames currently pushed */
} call_frame;

/* shopt option state; builtins.c has the single name -> field table */
typedef struct shopt_options {
        int extglob, nullglob, failglob, dotglob;
        int nocaseglob, globstar, lastpipe, globskipdots;
        int expand_aliases, sourcepath, inherit_errexit;
        int huponexit, nocasematch;
        int extdebug;
        int xpg_echo;
        int execfail;
        int shift_verbose;
        int localvar_inherit;
        int localvar_unset;
        int cdable_vars;
} shopt_options;

/* getopts internal state; saved around function calls with local OPTIND.
 * The OPTIND/OPTARG variables themselves live in the variable scope. */
typedef struct getopts_state {
        int pos;               /* position inside a combined -abc argument */
        int ind_last;          /* last OPTIND value seen */
        var* nullable ind_var; /* OPTIND binding it belonged to */
        int assigned;          /* OPTIND was assigned: restart */
} getopts_state;

/* exception/resume machinery: the active frame, the pending exception and
 * the flags that decide whether a command or the reader resumes */
typedef struct exception_state {
        exn_frame* nullable exn;
        int exn_kind;
        int exn_code;
        int exn_count;
        int resume_top;   /* resume after arithmetic errors at top-level commands */
        int resume_abort; /* ... and after assignment-abort errors (file units) */
        int errexit_ignore;
} exception_state;

/* hooks into exec.c (avoid header cycles) */
typedef struct exec_hooks {
        char* nonnull (*nullable cmdsub)(struct shell* nonnull sh, const char* nonnull text);
        pid_t (*nullable spawn_text)(struct shell* nonnull sh, const char* nonnull text,
                                     int in_fd, int out_fd);
        int (*nullable run_text)(struct shell* nonnull sh, const char* nonnull text);
        char* nonnull (*nullable cmdsub_ast)(struct shell* nonnull sh, command* nonnull ast);
        pid_t (*nullable spawn_ast)(struct shell* nonnull sh, command* nonnull ast, int in_fd,
                                    int out_fd);
        int (*nullable run_ast_capture)(struct shell* nonnull sh, command* nonnull ast,
                                        char* nullable* nonnull out);
} exec_hooks;

typedef struct shell {
        var_scope* nonnull globals;
        var_scope* nonnull scope;

        int last_status;
        pid_t last_bg_pid;
        pid_t shell_pid;

        call_frame cf;

        int loop_depth;
        int interactive;
        int in_subshell;

        /* exception and resume state */
        exception_state xs;
        int exec_depth; /* current exec nesting */

        func_entry* nullable functions;
        hashed_cmd* nullable hashed;

        /* signal and trap state */
        trap_state ts;

        /* set -o option state */
        shell_options opts;

        /* process-substitution and other per-command resources */
        exec_ctx ec;
        /* shopt option state */
        shopt_options shopts;

        unsigned int rand_state;
        time_t start_time;

        /* hooks into exec.c (avoid header cycles) */
        exec_hooks hooks;

        char* nullable last_arg;
        getopts_state getopts;
        int expand_failed;          /* failglob: abandon the current command */
        char* nullable logical_pwd; /* $PWD as tracked internally (pwd -L) */
        int args_seeded;            /* BASH_ARGC/BASH_ARGV main frame exists */
        int debug_case;             /* EVIL_DEBUG_CASE: trace case matching */
        int debug_ast;              /* EVIL_DUMP_AST: dump every parsed AST */
        int pipe_amp_pending;       /* |&: dup 2>&1 after command redirections */
        job_state js;
        pid_t shell_pgid;
        int tty_fd;
        sh_opt_save* nullable opt_saves;

        /* reader/parser state (input stack, lines, input mode) */
        parser_state ps;

        /* misc runtime state */
        int subst_status;
        var_scope* nullable function_scope;
        arena* nullable cur_arena;
        int arena_keep;
        arena main_arena; /* persistent arena for the top-level flow (flushed) */
} shell;

/* implemented in exec.c: print error and abort current command */
void sh_error(shell* nonnull sh, int status, const char* nonnull fmt, ...)
    PRINTF_FMT(3, 4) NORETURN;
/* like sh_error but only aborts the current command, not the shell */
void sh_expand_error(shell* nonnull sh, int status, const char* nonnull fmt, ...)
    PRINTF_FMT(3, 4) NORETURN;
/* arithmetic error: aborts the current input unit (bash semantics) */
void sh_arith_error(shell* nonnull sh, const char* nonnull fmt, ...)
    PRINTF_FMT(2, 3) NORETURN;

/* shared with btest.c: one-letter file test and file comparisons */
int sh_file_test(char o, const char* nonnull arg);
int sh_file_cmp(const char* nonnull a, const char* nonnull op, const char* nonnull b);

#endif
