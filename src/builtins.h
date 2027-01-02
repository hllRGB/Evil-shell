// vim: set sw=8 ts=8 et:
#ifndef SH_BUILTINS_H
#define SH_BUILTINS_H

#include "shell.h"

typedef struct builtin {
        const char* nonnull name;
        int (*nonnull fn)(shell* nonnull sh, int argc, char* nullable* nonnull argv);
        int special;
} builtin;

const builtin* nullable find_builtin(const shell* nonnull sh, const char* nonnull name);
/* append all enabled shopt option names (for $BASHOPTS) */
void shopt_all(const shell* nonnull sh, strvec* nonnull out);
/* enable bash's default shopt options (called from shell_init) */
void shopt_init_defaults(shell* nonnull sh);
/* apply options by name (for inherited BASHOPTS/SHELLOPTS) */
void shopt_set_by_name(shell* nonnull sh, const char* nonnull name, int on);
void setopt_set_by_name(shell* nonnull sh, const char* nonnull name, int on);
/* enabled set -o options, alphabetical (for $SHELLOPTS) */
void setopt_all(shell* nonnull sh, strvec* nonnull out);
/* state of one set -o option (unknown names are off) */
int shell_option_on(shell* nonnull sh, const char* nonnull name);
/* state of one shopt option (unknown names are off) */
int shell_shopt_on(const shell* nonnull sh, const char* nonnull name);
/* shared [[ ]]/test unary operators -v, -o, -R; -1 for others */
int shell_unary_special(shell* nonnull sh, const char* nonnull op,
                        const char* nonnull arg, int* nullable error);

/* an assignment to DIRSTACK updates the directory stack */
void sh_dirstack_from_array(shell* nonnull sh);
/* refresh DIRSTACK from PWD and the directory stack */
void sh_dirstack_sync(shell* nonnull sh);

/* read-only alias table lookup for the parser */
const char* nullable sh_alias_lookup(const char* nonnull name);
/* BASH_ALIASES special associative array <-> alias table */
void sh_alias_sync(shell* nonnull sh);
int sh_alias_define(const char* nonnull name, const char* nonnull val);

/* getopts internal state, saved around function calls with local OPTIND */
getopts_state sh_getopts_save(const shell* nonnull sh);
void sh_getopts_restore(shell* nonnull sh, getopts_state gs);

/* cache of reaped child statuses, so `wait PID' can be repeated */
int sh_reaped_lookup(const shell* nonnull sh, pid_t pid, int* nonnull st);
void sh_reaped_add(shell* nonnull sh, pid_t pid, int st);
/* set -b: print changed job statuses asynchronously before the next prompt */
void sh_jobs_notify(shell* nonnull sh);

/* read-only enumerators for programmable completion */
void sh_alias_all_names(strvec* nonnull out);
void sh_builtin_all_names(strvec* nonnull out);
void sh_keyword_all_names(strvec* nonnull out);
void sh_help_all_topics(strvec* nonnull out);
void sh_setopt_all_names(strvec* nonnull out);
void sh_shopt_all_names(strvec* nonnull out);
void sh_signal_all_names(strvec* nonnull out);

#define BI_CACHE_N 32
#define BI_CACHE_NAME 32

/* type definitions */
typedef struct shopt_def {
        const char* nonnull name;
        size_t offset;
} shopt_def;

typedef struct wait_target {
        int is_job;
        int job_id;
        pid_t pid;
} wait_target;

typedef struct alias_entry {
        char* nonnull name;
        char* nonnull value;
        struct alias_entry* nullable next;
} alias_entry;

typedef struct {
        char name[BI_CACHE_NAME];
        const builtin* nullable bi;
} bi_cache_ent;

/* bdeclare.c */
/* print `(...)' array/assoc body shared with the set builtin */
void sh_print_array_body(var* nonnull v);
typedef struct decl_opts {
        int set_mask, clear_mask;
        int global, print_mode, func_mode, func_name_only;
        int undo_ro, inherit;
        int argi;
} decl_opts;

/* bread.c */
#define BREAD_BUF_SIZE 8192
typedef struct bread_reader {
        int fd;
        int seekable;
        int64_t deadline; /* monotonic ms, -1 = no timeout */
        size_t pos;
        size_t len;
        char buf[BREAD_BUF_SIZE];
} bread_reader;

/* btest.c */
typedef struct texpr {
        shell* nonnull sh;
        int argc;
        char* nullable* nonnull argv;
        int pos;
        int err;
        const char* nonnull cmdname;
        int depth;
} texpr;

struct ulimit_ent {
        char opt;
        int resource; /* -1: pipe size */
        rlim_t factor;
        const char* nonnull desc;
        const char* nullable units; /* NULL: no units */
};

#endif
