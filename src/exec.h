// vim: set sw=8 ts=8 et:
#ifndef SH_EXEC_H
#define SH_EXEC_H

#include "shell.h"

/* per-command scratch arena; NULL outside command execution */
static inline arena* nullable sh_scratch_arena(shell* nonnull sh)
{
        return sh->ec.scratch_depth > 0 ? &sh->ec.scratch : NULL;
}

void shell_init(shell* nonnull sh, char* nullable* nonnull envp);
/* detach signal handlers from SH before its stack frame goes away */
void shell_shutdown(void);
int exec_command(shell* nonnull sh, command* nullable c);
int sh_exec_text(shell* nonnull sh, const char* nonnull text);
/* run the input stack until LIMIT is the top source (NULL = empty).
 * Stops at `exit' and leaves the exception for the caller. */
int sh_run_input(shell* nonnull sh, const input_source* nullable limit);
/* push TEXT as a STRING input source, run it, then pop back to LIMIT */
int sh_run_string_input(shell* nonnull sh, const char* nonnull text);
/* one text unit with a fresh exception frame (restores the outer frame) */
int sh_run_top(shell* nonnull sh, const char* nonnull text, int resume_top_level);
int sh_run_argv(shell* nonnull sh, int argc, char* nullable* nonnull argv,
                int bypass_functions);
int sh_run_builtin_argv(shell* nonnull sh, int argc, char* nullable* nonnull argv);
int sh_source(shell* nonnull sh, const char* nonnull path, int argc,
              char* nullable* nullable argv);
void sh_run_exit_trap(shell* nonnull sh);
/* refresh a dynamic special variable's display value (RANDOM, SECONDS) */
void sh_sync_special_var(shell* nonnull sh, var* nonnull v);
/* lazily render $BASH_COMMAND from the current AST (cached by AST node) */
const char* nonnull sh_bash_command(shell* nonnull sh);
/* sync a BASH_COMMAND var's value from the current AST before it is read */
void sh_bash_command_sync(shell* nonnull sh, var* nonnull v);
/* reapply locale after a locale-related shell variable changes */
void sh_locale_var_changed(shell* nonnull sh, const char* nonnull name);
/* dispatch a special-variable change hook stored in var.hook */
void sh_var_hook(shell* nonnull sh, var* nonnull v);
/* recompute the cached EVIL_NEST_MAX after its binding is removed */
void sh_nest_max_recompute(shell* nonnull sh);
/* bash-compatible RANDOM generator (Park-Miller + xor fold) */
int sh_random_next(shell* nonnull sh);
void sh_random_seed(shell* nonnull sh, intmax_t seed);
/* convert a value for storage in a variable (integer, case attrs) */
char* nonnull sh_convert_value(shell* nonnull sh, var* nonnull v, const char* nonnull val,
                               int* nonnull append);
/* store a value in a variable, an array element or an assoc element */
int sh_element_set(shell* nonnull sh, var* nonnull v, int has_idx, const char* nullable key,
                   intmax_t idx, int append, const char* nonnull val);
/* store an assignment at an optional subscript (exec.c; shared with expand.c) */
int sh_store_assignment(shell* nonnull sh, var* nonnull v, const char* nullable eff_sub,
                        const char* nonnull diag_name, int append, const char* nonnull val);
/* apply parsed compound array assignment values to V */
int sh_apply_array_values(shell* nonnull sh, var* nonnull v, word_list* nullable values, int append);
void sh_run_pending_traps(shell* nonnull sh);
void sh_set_trap(shell* nonnull sh, int sig, const char* nullable action);
const char* nullable sh_get_trap(const shell* nonnull sh, int sig);
/* borrowed entry for SIG (see exec.c); valid until the next trap mutation */
const trap_entry* nullable sh_trap_find(const shell* nonnull sh, int sig);
int sh_trap_set_depth(const shell* nonnull sh, int sig);
int sh_debug_trap_active(const shell* nonnull sh);
/* names a restricted shell refuses to assign or unset (bash) */
int sh_restricted_name(const shell* nonnull sh, const char* nonnull name);
/* dynamic bash arrays whose values may not be assigned (noassign) */
int sh_var_noassign(const shell* nonnull sh, const char* nonnull name);
func_entry* nullable sh_find_function(const shell* nonnull sh, const char* nonnull name);
int sh_unset_function(shell* nonnull sh, const char* nonnull name);
void sh_print_func_def(const func_entry* nonnull f);
/* command hash table (the hash builtin) */
char* nullable sh_hash_get(shell* nonnull sh, const char* nonnull name, int bump);
void sh_hash_insert(shell* nonnull sh, const char* nonnull name,
                    const char* nonnull path);
int sh_hash_remove(shell* nonnull sh, const char* nonnull name);
void sh_hash_clear(shell* nonnull sh);
hashed_cmd* nullable sh_hash_list(const shell* nonnull sh);
/* find name in PATH and add it to the hash; 0 on success */
int sh_hash_path(shell* nonnull sh, const char* nonnull name);
int sh_parse_and_exec(shell* nonnull sh, const char* nonnull text, int interactive_mode);
/* top-level entry: reuses the shell's persistent arena (flush after use).
 * resume_top_level: continue at the next top-level command after an
 * arithmetic error (bash file/source semantics). */
int sh_exec_text_reuse(shell* nonnull sh, const char* nonnull text, int resume_top_level);
int sh_exec_replace(shell* nonnull sh, int argc, char* nullable* nonnull argv,
                    int clear_env, const char* nullable exe);
/* the shell instance owning this process (NULL before initialization) */
shell* nullable sh_current(void);
/* seed the main frame of BASH_ARGC/BASH_ARGV (after arguments are set) */
void sh_args_init(shell* nonnull sh);
/* a coprocess was reaped: close fds and unset NAME/NAME_PID */
void sh_coproc_reap(shell* nonnull sh, job* nonnull j);
/* %N job lookup: N counts from the oldest job */
job* nullable sh_job_by_number(const shell* nonnull sh, int n);
/* the %N of a job (0 when it is not in the table) */
int sh_job_number(const shell* nonnull sh, const job* nonnull target);
/* full job spec: %N, %+, %-, %%, %?str, %str */
job* nullable sh_job_by_spec(const shell* nonnull sh, const char* nonnull spec);
void sh_throw(shell* nonnull sh, int kind, int code, int count);
int sh_job_bg(shell* nonnull sh, job* nonnull j);
int sh_job_fg(shell* nonnull sh, job* nonnull j);
int sh_job_fg_run(shell* nonnull sh, job* nonnull j);
void sh_job_poll(shell* nonnull sh);
int sh_job_reaped(shell* nonnull sh, pid_t pid, int st);
void sh_job_remove(shell* nonnull sh, job* nonnull j);
/* reap queued/nonblocking child statuses and update jobs/procsubs/cache */
void sh_reap_pending(shell* nonnull sh);
void sh_reap_reset(shell* nonnull sh);
/* wait for one child status; 1=status, 0=ECHILD, -2=wait builtin trap */
int sh_wait_any_child(shell* nonnull sh, int wait_builtin, pid_t* nonnull out_pid,
                      int* nonnull out_st, int* nullable trap_sig);
/* wait for PID: 1=status, 0=not a child/ECHILD, -2=wait builtin trap */
int sh_wait_pid(shell* nonnull sh, pid_t pid, int* nonnull out_st, int wait_builtin,
                int* nullable trap_sig);
void sh_procsub_add(shell* nonnull sh, pid_t pid);
void sh_procsub_delete(shell* nonnull sh, pid_t pid);
void sh_procsub_prune(shell* nonnull sh);
void sh_job_hangup_all(shell* nonnull sh);
void sh_job_init_control(shell* nonnull sh);
/* refresh LINES/COLUMNS from the terminal (checkwinsize) */
void sh_update_winsize(shell* nonnull sh);
/* render a command AST back to text (used by declare -f and jobs) */
char* nonnull sh_command_to_text(const command* nullable c);
/* `local -': save/restore shell options around a function */
void sh_save_options(shell* nonnull sh);
void sh_restore_options(shell* nonnull sh);

/* type definitions */
typedef struct hot_var {
        var* nullable v;
        unsigned long gen;
} hot_var;

typedef struct saved_fd {
        int fd;
        int saved; /* -1: fd was closed */
} saved_fd;

typedef struct redir_save {
        saved_fd* nullable v;
        size_t n;
        size_t cap;
} redir_save;

typedef struct redir_file_spec {
        int flags;
        int def_fd;
        int noclobber;
} redir_file_spec;

typedef struct assign_item {
        char* nonnull name;
        char* nullable sub;
        int append;
        char* nullable value;
        word* nullable rhs;     /* compiled RHS (expanded lazily, in order) */
        char* nonnull rhs_text; /* raw RHS for the fallback path */
        struct assign_item* nullable next;
} assign_item;

typedef struct array_item {
        char* nonnull name;
        int append;
        word_list* nullable values;
        int after_command;
        /* declaration builtin arrays expand before the local exists (bash) */
        strvec expanded;
        unsigned char* nullable expanded_form;
        int has_expanded;
        /* the command itself may make the variable readonly before this
         * item is applied (`declare -r a=(...)`): allow that one write */
        int allow_ro;
        /* array/assoc attr requested by a readonly compound assignment */
        int attr_hint;
        struct array_item* nullable next;
} array_item;

typedef struct arr_save {
        char* nullable* nullable arr;
        size_t len;
        var_sparse* nullable sparse;
        var view; /* shallow view of the saved contents for iteration */
        var* nullable v;
        const char* nullable name;
        unsigned long id; /* v's id at push time */
} arr_save;

typedef struct reader_ctx {
        shell* nonnull sh;
        const input_source* nullable limit;
        strbuf chunk;
        int eof;
} reader_ctx;

#endif
