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
        int arena_depth; /* command-arena depth at frame entry */
        int in_err_trap;
} exn_frame;

/* immutable function definition held by both the hash table entry and every
 * active call: name, source and line travel with the AST so that unset -f or
 * redefinition of a running function cannot invalidate the executing frame */
typedef struct func_body {
        unsigned refs;
        char* nonnull name;
        char* nullable source; /* file where the function was defined */
        int line;              /* definition line */
        command* nonnull cmd;
        redirect* nullable redirs;
} func_body;

typedef struct func_entry {
        char* nonnull name;
        char* nullable source;      /* file where the function was defined */
        char* nullable source_text; /* original definition text (persistent copy) */
        char* nullable body_text;   /* original body text (for environment export) */
        func_body* nonnull body;
        int line; /* definition line */
        unsigned id;
        int attrs; /* V_READONLY, ... */
        struct func_entry* nullable next;
        struct func_entry* nullable hnext; /* function hash chain */
} func_entry;

#define FUNC_HASH_BUCKETS 256

typedef struct job {
        int id;    /* stable job number (slot + 1) */
        pid_t pid; /* process group leader / first pid */
        pid_t pgid;
        pid_t* nullable pids; /* pipeline members */
        int* nullable pstat;  /* wait status per member */
        unsigned char* nullable pdone;
        unsigned char* nullable pstopped;
        int npids;
        int status;
        int done;
        int stopped;
        int stop_sig;
        int changed;     /* state changed since last report */
        int nohup;       /* disown -h: never send SIGHUP */
        int job_control; /* started with monitor mode */
        int foreground;
        char* nullable cmd;            /* full rendered command text */
        char* nullable* nullable pcmd; /* per-member text for jobs -l */
        char* nullable coproc_name;
        int coproc_fds[2];
        int ncoproc_fds;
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
        free(j->pids);
        free(j->pstat);
        free(j->pdone);
        free(j->pstopped);
        free(j->cmd);
        if (j->pcmd) {
                for (int i = 0; i < j->npids; i++)
                        free(j->pcmd[i]);
                free(j->pcmd);
        }
        free(j->coproc_name);
        free(j);
}

/* saved shell options for `local -' */
typedef struct sh_opt_save {
        int depth;
        int errexit, errtrace, nounset, xtrace, verbose, noglob, noexec;
        int allexport, monitor, notify, noclobber, physical, pipefail, onecmd, posix, keyword;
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
        int pipefail, keyword;
        sh_opt_save* nullable saves; /* undo log for `local -' */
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
        int set_depth;        /* function depth when the trap was set */
        unsigned set_func_id; /* function where the trap was set (0 = none) */
        int reset;            /* inherited into a subshell but reset there */
        char* nullable action;
} trap_entry;

/* signal/trap state: saved and restored at command and subshell boundaries */
typedef struct trap_state {
        trap_entry traps[SH_MAX_SIG + 8];
        int ntrap_entries;
        /* signals whose disposition is not SIG_DFL:
         * a forked child only has to reset those */
        unsigned char sig_dirty[SH_MAX_SIG + 1];
        unsigned char exit_armed[SH_MAX_SIG + 1];
        volatile sig_atomic_t signal_pending[SH_MAX_SIG + 1];
        volatile sig_atomic_t signal_any; /* fast check: any pending signal */
        int in_trap;
        int in_err_trap; /* running the ERR trap: no recursion, errexit applies */
        volatile sig_atomic_t last_signal;
        volatile sig_atomic_t sigchld; /* a child died: reap at the next boundary */
        int exit_trap_armed;           /* caught fatal signals to run EXIT trap */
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
        int current_line;             /* line of the command being executed */
        int last_cmd_line;            /* line of the last command that ran */
        int trap_lineno;              /* $LINENO inside a trap: the triggering line */
        int last_parse_error_kind;    /* parse_error_kind of the last unit error */
} parser_state;

/* per-command execution context: resources owned by the running command */
typedef struct exec_ctx {
        int* nullable procsub_fds; /* process-substitution fds */
        int procsub_n;
        int procsub_cap;
        const command* nullable bc_cmd; /* cached BASH_COMMAND source node */
        char* nullable bc_text;         /* cached rendered BASH_COMMAND text */
        int bc_dynamic;                 /* BASH_COMMAND dynamic (until unset) */
        char* nullable exit_bc;         /* BASH_COMMAND captured at exit (or EOF notice) */
        int exit_bc_set;
        int pipe_amp;                   /* |&: dup 2>&1 after command redirections */
        int debug_pre_trap;             /* parent already ran DEBUG for this child */
        int debug_pre_status;
        /* scratch arena for command-scoped temporaries: the outermost
         * exec_command() checkpoints it, nested calls share it */
        arena scratch;
        int scratch_depth;
        /* temp scratch for one word expansion: checkpointed per expansion,
         * reused across words and reclaimed at the outermost command */
        arena xf_arena;
} exec_ctx;

/* a child that was reaped; `wait PID' can be repeated */
typedef struct reaped_child {
        int pid;
        int status;
} reaped_child;

#define SH_REAPQ_CAP 4096
#define SH_REAPED_CAP 4096

/* status captured in the SIGCHLD handler and processed by the main flow */
typedef struct reap_event {
        pid_t pid;
        int status;
} reap_event;

/* an asynchronous process-substitution child */
typedef struct procsub {
        pid_t pid;
        int status;
        int done;
        struct procsub* nullable next;
} procsub;

/* job control state */
typedef struct job_state {
        job* nullable jobs;
        job* nullable current;
        job* nullable previous;
        reaped_child* nullable reaped;
        int nreaped;
        int reaped_cap;
        int reaped_head;
        reap_event* nullable q; /* SIGCHLD handler -> main reaping queue */
        volatile sig_atomic_t qhead;
        volatile sig_atomic_t qtail;
        procsub* nullable procs;
} job_state;

/* positional parameters and function/source call depths */
typedef struct call_frame {
        char* nullable argv0;
        char* nullable* nullable argv; /* positional parameters */
        int argc;
        char* nullable* nullable argv_alloc; /* owned base of argv (NULL when borrowed) */
        size_t argv_alloc_len;               /* entries in argv_alloc, including the NULL */
        int func_depth;
        int source_depth;
        const char* nullable funcname;
        int funcname_disabled; /* unset FUNCNAME: never repopulate (bash) */
        int main_frames;       /* FUNCNAME 'main' frames currently pushed */
        int args_seeded;       /* BASH_ARGC/BASH_ARGV main frame exists */
} call_frame;

/* state-only option not backed by a dedicated field */
typedef struct extra_opt {
        char* nonnull name;
        int on;
        int kind; /* 0 = shopt namespace, 1 = set -o namespace */
        struct extra_opt* nullable next;
} extra_opt;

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
        int promptvars;
        int patsub_replacement;
        int checkwinsize;
        int autocd;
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
        /* explicit return/break/continue propagation (no longjmp) */
        int flow_kind;  /* EXN_NONE / EXN_RETURN / EXN_BREAK / EXN_CONTINUE */
        int flow_code;
        int flow_count;
} exception_state;

/* hooks into exec.c (avoid header cycles) */
typedef struct exec_hooks {
        char* nonnull (*nullable cmdsub_ast)(struct shell* nonnull sh, command* nonnull ast);
        pid_t (*nullable spawn_ast)(struct shell* nonnull sh, command* nonnull ast, int in_fd,
                                    int out_fd);
        int (*nullable run_ast_capture)(struct shell* nonnull sh, command* nonnull ast,
                                        int valsub, char* nullable* nonnull out);
} exec_hooks;

/* process and terminal identity: written once at startup, then read-only */
typedef struct proc_ident {
        pid_t pid;
        pid_t pgid;
        int tty;
} proc_ident;

/* how this process relates to the session (forked subshell / interactive) */
typedef struct session_state {
        int interactive;
        int subshell;
        int login;
        int async_child;
        int job_control; /* effective job control (off in inherited subshells) */
        pid_t job_pgid;
        int cmd_number;   /* interactive command number (\#) */
        int xtrace_level; /* parse/eval/substitution indirection for PS4 */
} session_state;

/* observable results of the last command or expansion ($? $! $_ ...) */
typedef struct last_cmd {
        int status;
        int subst;
        pid_t bg_pid;
        char* nullable arg;
} last_cmd;

/* command namespaces: functions, the hash table and disabled builtins
 * (all inherited by forks) */
typedef struct cmd_tables {
        func_entry* nullable functions;
        func_entry* nullable func_hash[FUNC_HASH_BUCKETS];
        hashed_cmd* nullable hashed;
        strvec disabled;
} cmd_tables;

#if EVIL_ENABLE_DEBUG
/* startup debug flags (immutable after init) */
typedef struct debug_flags {
        int case_trace;     /* EVIL_DEBUG_CASE */
        int ast_dump;       /* EVIL_DUMP_AST */
        int scratch_poison; /* EVIL_DEBUG_ARENA: poison restored scratch */
} debug_flags;
#endif

/* loop/exec nesting: cleared and restored at function and subshell boundaries */
typedef struct nest_state {
        int loop;
        int exec;
        int funsub; /* ${ cmd; } bodies: `return' is in scope (bash) */
} nest_state;

/* arena of the current input unit: where allocations go and how the unit
 * releases them (flush into main or reset the temporary arena) */
typedef struct arena_state {
        arena* nullable cur;
        arena main; /* persistent arena for the top-level flow (flushed) */
} arena_state;

typedef struct shell {
        var_scope* nonnull globals;
        var_scope* nonnull scope;

        last_cmd lc;
        proc_ident proc;

        call_frame cf;

        nest_state nest;
        session_state sess;

        /* exception and resume state */
        exception_state xs;

        cmd_tables cmds;

        /* signal and trap state */
        trap_state ts;

        /* set -o option state */
        shell_options opts;

        /* process-substitution and other per-command resources */
        exec_ctx ec;
        /* shopt option state */
        shopt_options shopts;
        extra_opt* nullable extra_opts; /* state-only options of both namespaces */

        unsigned int rand_state;
        int last_random;
        time_t start_time;
        int nest_max_cfg; /* cached EVIL_NEST_MAX; updated by the var hook */

        /* hooks into exec.c (avoid header cycles) */
        exec_hooks hooks;

        getopts_state getopts;
        char* nullable logical_pwd; /* $PWD as tracked internally (pwd -L) */
        strvec dirstack;            /* pushd/popd stack, bottom first */
#if EVIL_ENABLE_DEBUG
        debug_flags dbg;
#endif
        job_state js;

        /* reader/parser state (input stack, lines, input mode) */
        parser_state ps;

        /* misc runtime state */
        var_scope* nullable function_scope;
        arena_state ar;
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
