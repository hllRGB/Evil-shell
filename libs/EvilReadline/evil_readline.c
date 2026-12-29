// vim: set sw=8 ts=8 et:
#include "evil_readline.h"

#include <setjmp.h>
#include <signal.h>

static int readline_interrupted;

#if defined(HAVE_READLINE)
#include <readline/history.h>
#include <readline/keymaps.h>
#include <readline/readline.h>

static sigjmp_buf readline_interrupt_jb;
static volatile sig_atomic_t readline_got_sigint;

static void readline_sigint_handler(int sig)
{
        (void)sig;
        readline_got_sigint = 1;
}

static int readline_signal_event_hook(void)
{
        if (!readline_got_sigint)
                return 0;
        rl_cleanup_after_signal();
        rl_signal_event_hook = NULL;
        fputc('\n', rl_outstream);
        fflush(rl_outstream);
        siglongjmp(readline_interrupt_jb, 1);
        return 0;
}

static char* nullable readline_read_with_sigint(const char* nonnull prompt)
{
        struct sigaction sa;
        struct sigaction old;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = readline_sigint_handler;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGINT, &sa, &old);
        readline_got_sigint = 0;
        if (sigsetjmp(readline_interrupt_jb, 1)) {
                readline_got_sigint = 0;
                readline_interrupted = 1;
                sigaction(SIGINT, &old, NULL);
                return NULL;
        }
        rl_signal_event_hook = readline_signal_event_hook;
        char* nullable line = readline(prompt);
        rl_signal_event_hook = NULL;
        sigaction(SIGINT, &old, NULL);
        return line;
}

static int evil_magic_space(int count, int key)
{
        (void)key;
        return rl_insert(count, ' ');
}

static char* nullable reedit_text;
static rl_hook_func_t* nullable old_startup_hook;

static int reedit_startup_hook(void)
{
        if (reedit_text) {
                rl_insert_text(reedit_text);
                free(reedit_text);
                reedit_text = NULL;
                rl_startup_hook = old_startup_hook;
        }
        return 0;
}

static const char* nullable edit_initial;
static rl_hook_func_t* nullable edit_old_hook;

static int edit_startup_hook(void)
{
        int r = 0;
        if (edit_old_hook)
                r = edit_old_hook();
        if (edit_initial) {
                r |= rl_insert_text(edit_initial);
                edit_initial = NULL;
                rl_startup_hook = edit_old_hook;
                edit_old_hook = NULL;
        }
        return r;
}
#endif

static int initialized;

static int editing_mode_vi;

void evil_readline_reedit(const char* nonnull line)
{
#if defined(HAVE_READLINE)
        free(reedit_text);
        reedit_text = xstrdup(line);
        old_startup_hook = rl_startup_hook;
        rl_startup_hook = reedit_startup_hook;
#else
        (void)line;
#endif
}

int evil_readline_is_enabled(void)
{
#if defined(HAVE_READLINE)
        return 1;
#else
        return 0;
#endif
}

void evil_readline_set_editing_mode(int vi)
{
        editing_mode_vi = vi;
#if defined(HAVE_READLINE)
        if (!initialized)
                return;
        if (vi)
                rl_vi_editing_mode(1, 0);
        else
                rl_emacs_editing_mode(1, 0);
#else
        (void)vi;
#endif
}

int evil_readline_get_editing_mode(void)
{
#if defined(HAVE_READLINE)
        return initialized ? rl_editing_mode == 0 : editing_mode_vi;
#else
        return editing_mode_vi;
#endif
}

void evil_readline_init(void)
{
        if (initialized)
                return;
        initialized = 1;
#if defined(HAVE_READLINE)
        using_history();
        const char* nullable term = getenv("TERM");
        if (term)
                rl_terminal_name = term;
        rl_instream = stdin;
        rl_outstream = stderr;
        rl_readline_name = "Bash";
        rl_add_defun("magic-space", evil_magic_space, ' ');
        rl_initialize();
        evil_completion_init();
        if (editing_mode_vi)
                rl_vi_editing_mode(1, 0);
#endif
}

char* nullable evil_readline_read(const char* nonnull prompt)
{
        evil_readline_init();
#if defined(HAVE_READLINE)
        return readline_read_with_sigint(prompt);
#else
        fputs(prompt, stderr);
        fflush(stderr);
        char* nullable line = NULL;
        size_t cap = 0;
        ssize_t n = getline(&line, &cap, stdin);
        if (n < 0) {
                free(line);
                return NULL;
        }
        if (n > 0 && line[n - 1] == '\n')
                line[n - 1] = '\0';
        return line;
#endif
}

char* nullable evil_readline_read_edit(FILE* nonnull instream,
                                       const evil_readline_edit_opts* nonnull opts,
                                       int* nullable timed_out)
{
        if (timed_out)
                *timed_out = 0;
        evil_readline_init();
#if defined(HAVE_READLINE)
        FILE* nullable save_instream = rl_instream;
        rl_completion_func_t* nullable save_attempt = rl_attempted_completion_function;
        rl_hook_func_t* nullable save_startup = rl_startup_hook;
        int save_nchars = rl_num_chars_to_read;

        int delim_saved = 0;
        int old_ret_type = 0, old_delim_type = 0;
        rl_command_func_t* nullable old_ret_func = NULL;
        rl_command_func_t* nullable old_delim_func = NULL;
        Keymap edit_keymap = rl_get_keymap();
        if (opts->delim != '\n') {
                Keymap cmap = edit_keymap;
                old_ret_type = cmap[RETURN].type;
                old_ret_func = cmap[RETURN].function;
                cmap[RETURN].type = ISFUNC;
                cmap[RETURN].function = rl_insert;
                if (opts->delim >= 0) {
                        old_delim_type = cmap[opts->delim].type;
                        old_delim_func = cmap[opts->delim].function;
                        cmap[opts->delim].type = ISFUNC;
                        cmap[opts->delim].function = rl_newline;
                }
                delim_saved = 1;
        }
        if (!opts->use_bash_completion)
                rl_attempted_completion_function = NULL;
        if (opts->nchars > 0)
                rl_num_chars_to_read = opts->nchars;
        if (opts->timeout_ms > 0) {
                unsigned sec = (unsigned)(opts->timeout_ms / 1000);
                unsigned usec = (unsigned)((opts->timeout_ms % 1000) * 1000);
                rl_set_timeout(sec, usec);
        }
        if (opts->initial) {
                edit_initial = opts->initial;
                edit_old_hook = save_startup;
                rl_startup_hook = edit_startup_hook;
        }
        rl_instream = instream;
        char* nullable ret = readline(opts->prompt ? opts->prompt : "");
        int was_timeout = (!ret && RL_ISSTATE(RL_STATE_TIMEOUT));
        rl_instream = save_instream;
        if (opts->timeout_ms > 0)
                rl_clear_timeout();
        rl_attempted_completion_function = save_attempt;
        rl_num_chars_to_read = save_nchars;
        if (opts->initial) {
                edit_initial = NULL;
                edit_old_hook = NULL;
                if (rl_startup_hook == edit_startup_hook)
                        rl_startup_hook = save_startup;
        }
        if (delim_saved) {
                Keymap cmap = edit_keymap;
                cmap[RETURN].type = old_ret_type;
                cmap[RETURN].function = old_ret_func;
                if (opts->delim >= 0) {
                        cmap[opts->delim].type = old_delim_type;
                        cmap[opts->delim].function = old_delim_func;
                }
        }
        if (was_timeout && timed_out)
                *timed_out = 1;
        return ret;
#else
        (void)instream;
        (void)opts;
        return evil_readline_read(opts->prompt ? opts->prompt : "");
#endif
}

int evil_readline_take_interrupt(void)
{
        int r = readline_interrupted;
        readline_interrupted = 0;
        return r;
}

void evil_readline_restore_terminal(void)
{
#if defined(HAVE_READLINE)
        if (RL_ISSTATE(RL_STATE_TERMPREPPED))
                rl_deprep_terminal();
#endif
}

void evil_readline_add_history(const char* nonnull line)
{
#if defined(HAVE_READLINE)
        add_history(line);
#else
        (void)line;
#endif
}

int evil_readline_history_number(void)
{
#if defined(HAVE_READLINE)
        using_history();
        return history_base + history_length;
#else
        return 1;
#endif
}
