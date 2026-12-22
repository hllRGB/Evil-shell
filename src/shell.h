// vim: set sw=8 ts=8 et:
#ifndef SH_SHELL_H
#define SH_SHELL_H

#include "ast.h"
#include "input.h"
#include "var.h"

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
        struct exn_frame* prev;
        int redir_depth; /* active redirect saves to unwind on catch */
        int exec_depth;  /* exec nesting at frame entry */
        int in_err_trap;
} exn_frame;

typedef struct func_entry {
        char* name;
        char* source;      /* file where the function was defined */
        char* source_text; /* original definition text (persistent copy) */
        char* body_text;   /* original body text (for environment export) */
        command* body;
        redirect* redirs;
        int line;  /* definition line */
        int attrs; /* V_READONLY, ... */
        struct func_entry* next;
} func_entry;

typedef struct job {
        pid_t pid;
        pid_t pgid; /* process group (0 = same as pid) */
        int status;
        int done;
        int stopped;
        int nohup;         /* disown -h: never send SIGHUP */
        char* cmd;         /* rendered command text */
        char* coproc_name; /* coprocess variable name, if any */
        struct job* next;
} job;

/* cached command -> pathname (the `hash' builtin) */
typedef struct hashed_cmd {
        char* name;
        char* path;
        unsigned hits;
        struct hashed_cmd* next;
} hashed_cmd;

static inline void job_free(job* j)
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
        struct sh_opt_save* next;
} sh_opt_save;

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
        char* action;
} trap_entry;

typedef struct shell {
        var_scope* nonnull globals;
        var_scope* nonnull scope;

        int last_status;
        pid_t last_bg_pid;
        pid_t shell_pid;

        int pipefail;
        int errexit_ignore;

        char* argv0;
        char** argv; /* positional parameters */
        int argc;
        char** argv_alloc;    /* owned base of argv (NULL when borrowed) */
        size_t argv_alloc_len; /* entries in argv_alloc, including the NULL */
        char** saved_argv;
        int saved_argc;

        int func_depth;
        int source_depth;
        int loop_depth;
        int interactive;
        int in_subshell;

        exn_frame* exn;
        int exn_kind;
        int exn_code;
        int exn_count;
        int exec_depth; /* current exec nesting */
        int nest_max;   /* EVIL_NEST_MAX */

        func_entry* functions;
        job* jobs;
        hashed_cmd* hashed;

        trap_entry traps[SH_MAX_SIG + 8];
        int ntrap_entries;
        volatile sig_atomic_t signal_pending[SH_MAX_SIG + 1];
        volatile sig_atomic_t signal_any; /* fast check: any pending signal */

        int opt_errexit, opt_nounset, opt_xtrace, opt_verbose, opt_noglob;
        int restricted; /* -r: restricted shell */
        int opt_braceexpand;
        int opt_hashall;
        int opt_noexec, opt_allexport, opt_posix, opt_monitor, opt_notify;
        int opt_onecmd, opt_noclobber, opt_physical, opt_errtrace, opt_functrace;
        int in_trap;
        int in_err_trap; /* running the ERR trap: no recursion, errexit applies */
        volatile sig_atomic_t last_signal;
        int exit_trap_armed; /* caught fatal signals to run EXIT trap */

        /* process-substitution fds owned by the current command */
        int procsub_fds[256];
        int procsub_n;
        int shopt_extglob, shopt_nullglob, shopt_failglob, shopt_dotglob;
        int shopt_nocaseglob, shopt_globstar, shopt_lastpipe, shopt_globskipdots;
        int shopt_expand_aliases, shopt_sourcepath, shopt_inherit_errexit;
        int shopt_huponexit, shopt_nocasematch;

        unsigned int rand_state;
        time_t start_time;

        /* hooks into exec.c (avoid header cycles) */
        char* (*cmdsub)(struct shell* sh, const char* text);
        pid_t (*spawn_text)(struct shell* sh, const char* text, int in_fd, int out_fd);
        int (*run_text)(struct shell* sh, const char* text);
        char* (*cmdsub_ast)(struct shell* sh, command* ast);
        pid_t (*spawn_ast)(struct shell* sh, command* ast, int in_fd, int out_fd);
        int (*run_ast_capture)(struct shell* sh, command* ast, char** out);

        char* last_arg;
        const char* funcname;
        int funcname_disabled; /* unset FUNCNAME: never repopulate (bash) */
        int optind_assigned;   /* OPTIND was assigned: getopts restarts */
        int expand_failed;     /* failglob: abandon the current command */
        int mode_c;            /* -c: command string */
        int mode_s;            /* -s / stdin input */
        char* logical_pwd;     /* $PWD as tracked internally (pwd -L) */
        int shopt_extdebug;
        int args_seeded; /* BASH_ARGC/BASH_ARGV main frame exists */
        int debug_case;  /* EVIL_DEBUG_CASE: trace case matching */
        int debug_ast;   /* EVIL_DUMP_AST: dump every parsed AST */
        int shopt_xpg_echo;
        int shopt_execfail;
        int shopt_shift_verbose;
        int shopt_localvar_inherit;
        int shopt_localvar_unset;
        int shopt_cdable_vars;
        int pipe_amp_pending; /* |&: dup 2>&1 after command redirections */
        /* statuses of reaped children, so `wait PID' can be repeated */
        struct {
                int pid;
                int status;
        } reaped[64];
        int nreaped;
        int script_mode; /* running a script file (not -c/stdin) */
        const char* script_path;
        int main_frames;   /* FUNCNAME 'main' frames currently pushed */
        int resume_top;    /* resume after arithmetic errors at top-level commands */
        int resume_abort;  /* ... and after assignment-abort errors (file units) */
        int current_line;  /* line of the command being executed */
        int last_cmd_line; /* line of the last command that ran */
        int trap_lineno;   /* $LINENO inside a trap: the triggering line */
        int in_exit_trap;
        int exit_trap_status; /* status that triggered the EXIT trap */
        pid_t shell_pgid;
        int tty_fd;
        sh_opt_save* opt_saves;

        /* input source stack (scripts, eval, source, traps, aliases) */
        input_source* input;

        /* misc runtime state */
        int subst_status;
        var_scope* function_scope;
        arena* cur_arena;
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
