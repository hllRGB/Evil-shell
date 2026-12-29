// vim: set sw=8 ts=8 et:
#ifndef EVIL_READLINE_H
#define EVIL_READLINE_H

#include "common.h"

struct shell;

/* Initialize the line-editing layer. Idempotent. */
void evil_readline_init(void);

/* Whether interactive line editing is compiled in. */
int evil_readline_is_enabled(void);

/* Read one line using PROMPT. Returns a malloc'd line without its trailing
 * newline, or NULL on EOF/error. The caller owns the returned string. */
char* nullable evil_readline_read(const char* nonnull prompt);

/* Last evil_readline_read was aborted by Ctrl-C; clears the flag. */
int evil_readline_take_interrupt(void);
void evil_readline_restore_terminal(void);

/* read -e / read -E helper. */
typedef struct evil_readline_edit_opts {
        const char* nullable prompt;
        const char* nullable initial;
        int use_bash_completion;
        int nchars;
        int delim;
        int timeout_ms;
} evil_readline_edit_opts;

char* nullable evil_readline_read_edit(FILE* nonnull instream,
                                       const evil_readline_edit_opts* nonnull opts,
                                       int* nullable timed_out);

/* Add one line to the in-memory history list. */
void evil_readline_add_history(const char* nonnull line);

/* History event number for \! in prompts. */
int evil_readline_history_number(void);

/* Run PROMPT_COMMAND before a primary prompt; preserves $?. */
int evil_prompt_run_command(struct shell* nonnull sh);

/* Expand and print PS0 after reading a command, before execution. */
void evil_prompt_print_ps0(struct shell* nonnull sh);

/* Switch readline editing mode (0 = emacs, 1 = vi). */
void evil_readline_set_editing_mode(int vi);

/* Current readline editing mode after initialization (0 = emacs, 1 = vi). */
int evil_readline_get_editing_mode(void);

/* Implementation of the bind builtin. */
int evil_bind_command(struct shell* nonnull sh, int argc, char* nullable* nonnull argv);

/* History subsystem (bashhist.c / history / fc). */
void evil_history_preinit(struct shell* nonnull sh);
void evil_history_init(struct shell* nonnull sh);
void evil_history_save(struct shell* nonnull sh);
void evil_history_add_command(struct shell* nonnull sh, const char* nonnull line, int force);
int evil_history_pre_process(struct shell* nonnull sh, const char* nonnull line,
                             int print_changes, char* nullable* nonnull out);
int evil_history_command(struct shell* nonnull sh, int argc, char* nullable* nonnull argv);
int evil_fc_command(struct shell* nonnull sh, int argc, char* nullable* nonnull argv);
/* Queue text for the next readline() call (histverify / histreedit / fc). */
void evil_readline_reedit(const char* nonnull line);

/* Programmable completion subsystem (complete / compgen / compopt). */
void evil_completion_init(void);
int evil_complete_command(struct shell* nonnull sh, int argc, char* nullable* nonnull argv);
int evil_compgen_command(struct shell* nonnull sh, int argc, char* nullable* nonnull argv);
int evil_compopt_command(struct shell* nonnull sh, int argc, char* nullable* nonnull argv);

/* evil_complete.c internal types */
typedef struct compspec {
        unsigned long actions;
        unsigned long options;
        char* nullable globpat;
        char* nullable words;
        char* nullable prefix;
        char* nullable suffix;
        char* nullable funcname;
        char* nullable command;
        char* nullable filterpat;
} compspec;

typedef struct comp_entry {
        char* nonnull name;
        compspec cs;
        struct comp_entry* nullable next;
} comp_entry;

typedef struct line_tok {
        char* nonnull text;
        size_t start;
        size_t end;
} line_tok;

typedef struct line_toks {
        line_tok* nonnull v;
        size_t len;
        size_t cap;
} line_toks;

typedef struct cmd_context {
        char* nullable cmdname;
        int in_command_position;
        int has_command;
} cmd_context;

typedef struct comp_ctx {
        struct shell* nonnull sh;
        const char* nullable line;
        int point;
        const char* nonnull cmdname;
        int in_command_position;
        int filename_desired;
        int comp_type;
        int comp_key;
        int is_compgen;
        char* nullable compspec_name;
} comp_ctx;

typedef struct parsed_comp {
        unsigned long actions;
        unsigned long options;
        char* nullable globpat;
        char* nullable words;
        char* nullable prefix;
        char* nullable suffix;
        char* nullable funcname;
        char* nullable command;
        char* nullable filterpat;
        char* nullable varname;
        int pflag;
        int rflag;
        int Dflag;
        int Eflag;
        int Iflag;
        int opt_given;
        int argi;
} parsed_comp;

typedef struct match_gen {
        char* nullable* nullable items;
        size_t n;
        size_t idx;
} match_gen;

#endif
