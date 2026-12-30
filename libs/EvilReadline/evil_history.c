// vim: set sw=8 ts=8 et:
#include "evil_readline.h"

#include "builtins.h"
#include "exec.h"
#include "shell.h"
#include "var.h"
#include "util.h"

#if defined(HAVE_READLINE)
#include <readline/history.h>
#include <readline/readline.h>

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>

#define HC_IGNSPACE 0x01
#define HC_IGNDUPS 0x02
#define HC_ERASEDUPS 0x04
#define HC_IGNBOTH (HC_IGNSPACE | HC_IGNDUPS)

#define HISTSIZE_DEFAULT "500"

static int history_lines_this_session;
static int history_lines_in_file;
static int hist_last_line_added;
static int hist_last_line_pushed;

static const char* nullable hist_var(shell* nonnull sh, const char* nonnull name)
{
        return var_get_str(sh->scope, name);
}

static void hist_set_var(shell* nonnull sh, const char* nonnull name, const char* nonnull value)
{
        var* nullable v = var_find(sh->scope, name);
        if (!v)
                v = var_set(sh->scope, name);
        free(v->value);
        v->value = xstrdup(value);
}

static void hist_ensure_file(const char* nonnull filename)
{
        struct stat st;
        if (stat(filename, &st) == 0)
                return;
        int fd = open(filename, O_WRONLY | O_CREAT, 0600);
        if (fd >= 0)
                close(fd);
}

static int hist_valid_number(const char* nonnull s, intmax_t* nonnull out)
{
        if (!*s)
                return 0;
        char* nullable end = NULL;
        errno = 0;
        intmax_t v = strtoimax(s, &end, 10);
        if (errno || !end || *end)
                return 0;
        *out = v;
        return 1;
}

static void sync_histchars(shell* nonnull sh)
{
        const char* nullable hc = hist_var(sh, "histchars");
        if (!hc) {
                history_expansion_char = '!';
                history_subst_char = '^';
                history_comment_char = '#';
                return;
        }
        history_expansion_char = hc[0];
        if (hc[0] && hc[1]) {
                history_subst_char = hc[1];
                if (hc[2])
                        history_comment_char = hc[2];
        } else {
                history_subst_char = '^';
                history_comment_char = '#';
        }
}

static int history_control_from_var(shell* nonnull sh)
{
        const char* nullable v = hist_var(sh, "HISTCONTROL");
        if (!v || !*v)
                return 0;
        int flags = 0;
        char* nonnull cp = xstrdup(v);
        char* nullable sv = NULL;
        for (char* nullable t = strtok_r(cp, ":", &sv); t; t = strtok_r(NULL, ":", &sv)) {
                if (!strcmp(t, "ignorespace"))
                        flags |= HC_IGNSPACE;
                else if (!strcmp(t, "ignoredups"))
                        flags |= HC_IGNDUPS;
                else if (!strcmp(t, "ignoreboth"))
                        flags |= HC_IGNBOTH;
                else if (!strcmp(t, "erasedups"))
                        flags |= HC_ERASEDUPS;
        }
        free(cp);
        return flags;
}

static void sync_histsize(shell* nonnull sh)
{
        const char* nullable hs = hist_var(sh, "HISTSIZE");
        if (hs && *hs) {
                intmax_t num = 0;
                if (hist_valid_number(hs, &num)) {
                        if (num < 0) {
                                unstifle_history();
                        } else {
                                int hmax = num > INT_MAX ? INT_MAX : (int)num;
                                stifle_history(hmax);
                                hmax = where_history();
                                if (history_lines_this_session > hmax)
                                        history_lines_this_session = hmax;
                        }
                }
        } else {
                unstifle_history();
        }
        const char* nullable hf = hist_var(sh, "HISTFILESIZE");
        if (hf && *hf) {
                intmax_t num = 0;
                if (hist_valid_number(hf, &num) && num >= 0) {
                        int hmax = num > INT_MAX ? INT_MAX : (int)num;
                        const char* nullable file = hist_var(sh, "HISTFILE");
                        if (file && *file) {
                                history_truncate_file(file, hmax);
                                if (hmax < history_lines_in_file)
                                        history_lines_in_file = hmax;
                        }
                }
        }
}

static HIST_ENTRY* nullable last_history_entry(void)
{
        using_history();
        HIST_ENTRY* nullable he = previous_history();
        using_history();
        return he;
}

static int history_should_ignore(shell* nonnull sh, const char* nonnull line)
{
        const char* nullable pats = hist_var(sh, "HISTIGNORE");
        if (!pats || !*pats)
                return 0;
        const char* nullable last = NULL;
        HIST_ENTRY* nullable he = last_history_entry();
        if (he)
                last = he->line;
        char* nonnull cp = xstrdup(pats);
        char* nullable sv = NULL;
        int ignored = 0;
        for (char* nullable pat = strtok_r(cp, ":", &sv); pat; pat = strtok_r(NULL, ":", &sv)) {
                strbuf b;
                sb_init(&b);
                for (const char* nonnull p = pat; *p; p++) {
                        if (*p == '&' && last)
                                sb_puts(&b, last);
                        else
                                sb_putc(&b, *p);
                }
                char* nonnull expanded = sb_finish(&b);
                if (fnmatch(expanded, line, 0) == 0) {
                        free(expanded);
                        ignored = 1;
                        break;
                }
                free(expanded);
        }
        free(cp);
        return ignored;
}

static int check_history_control(shell* nonnull sh, const char* nonnull line, int flags)
{
        if (flags == 0)
                return 1;
        if ((flags & HC_IGNSPACE) && line[0] == ' ')
                return 0;
        if (flags & HC_IGNDUPS) {
                HIST_ENTRY* nullable temp = last_history_entry();
                if (temp && !strcmp(temp->line, line))
                        return 0;
        }
        return 1;
}

static void hc_erasedups(const char* nonnull line)
{
        using_history();
        for (;;) {
                HIST_ENTRY* nullable temp = previous_history();
                if (!temp)
                        break;
                if (!strcmp(temp->line, line)) {
                        int pos = where_history();
                        temp = remove_history(pos);
                        if (temp)
                                free_history_entry(temp);
                }
        }
        using_history();
}

static void really_add_history(const char* nonnull line)
{
        hist_last_line_added = 1;
        hist_last_line_pushed = 0;
        add_history(line);
        HIST_ENTRY* nullable* nullable list = history_list();
        if (list && history_length > 0 && list[history_length - 1]) {
                HIST_ENTRY* nonnull he = list[history_length - 1];
                free(he->timestamp);
                char ts[32];
                snprintf(ts, sizeof(ts), "#%lld", (long long)time(NULL));
                he->timestamp = xstrdup(ts);
        }
        history_lines_this_session++;
}

void evil_history_add_command(shell* nonnull sh, const char* nonnull line, int force)
{
        size_t len = strlen(line);
        while (len > 0 && line[len - 1] == '\n')
                len--;
        char* nonnull copy = xstrndup(line, len);
        if (!*copy) {
                free(copy);
                hist_last_line_added = 0;
                return;
        }
        int control = history_control_from_var(sh);
        if (!force && (!check_history_control(sh, copy, control) ||
                       history_should_ignore(sh, copy))) {
                hist_last_line_added = 0;
                free(copy);
                return;
        }
        if (control & HC_ERASEDUPS)
                hc_erasedups(copy);
        really_add_history(copy);
        using_history();
        free(copy);
}

static void hist_set_default_file(shell* nonnull sh)
{
        if (hist_var(sh, "HISTFILE"))
                return;
        const char* nullable home = hist_var(sh, "HOME");
        strbuf b;
        sb_init(&b);
        if (home && *home) {
                sb_printf(&b, "%s/%s", home,
                          sh->opts.posix ? ".sh_history" : ".bash_history");
        } else {
                sb_puts(&b, sh->opts.posix ? ".sh_history" : ".bash_history");
        }
        char* nonnull hf = sb_finish(&b);
        hist_set_var(sh, "HISTFILE", hf);
        free(hf);
}

void evil_history_preinit(shell* nonnull sh)
{
        if (shell_option_on(sh, "history"))
                hist_set_default_file(sh);
}

void evil_history_init(shell* nonnull sh)
{
        using_history();
        history_quotes_inhibit_expansion = 1;
        history_search_delimiter_chars = ";&()|<>";
        history_no_expand_chars = " \t\n\r=;&|()<>";
        sync_histchars(sh);
        if (!hist_var(sh, "HISTSIZE"))
                hist_set_var(sh, "HISTSIZE", HISTSIZE_DEFAULT);
        if (!hist_var(sh, "HISTFILESIZE")) {
                const char* nullable hs = hist_var(sh, "HISTSIZE");
                hist_set_var(sh, "HISTFILESIZE", hs ? hs : HISTSIZE_DEFAULT);
        }
        hist_set_default_file(sh);
        sync_histsize(sh);
        if (!shell_option_on(sh, "history"))
                return;
        if (history_lines_this_session == 0) {
                const char* nullable hf = hist_var(sh, "HISTFILE");
                if (hf && *hf && access(hf, R_OK) == 0) {
                        while (read_history(hf) == EINTR)
                                ;
                        history_lines_in_file = history_lines_read_from_file;
                        using_history();
                }
        }
}

static void hist_sync_write_timestamps(shell* nonnull sh)
{
        history_write_timestamps = hist_var(sh, "HISTTIMEFORMAT") != NULL;
}

void evil_history_save(shell* nonnull sh)
{
        if (!shell_option_on(sh, "history"))
                return;
        if (history_lines_this_session <= 0)
                return;
        const char* nullable hf = hist_var(sh, "HISTFILE");
        if (!hf || !*hf)
                return;
        hist_sync_write_timestamps(sh);
        int result;
        using_history();
        if (shell_shopt_on(sh, "histappend") ||
            history_lines_this_session <= where_history()) {
                hist_ensure_file(hf);
                result = append_history(history_lines_this_session, hf);
                history_lines_in_file += history_lines_this_session;
        } else {
                result = write_history(hf);
                history_lines_in_file = history_lines_written_to_file;
        }
        (void)result;
        history_lines_this_session = 0;
        sync_histsize(sh);
}

static int hist_inhibit_expansion(char* string, int i)
{
        if (i > 0 && string[i - 1] == '[' && strchr(string + i + 1, ']'))
                return 1;
        if (i > 1 && string[i - 1] == '{' && string[i - 2] == '$' &&
            strchr(string + i + 1, '}'))
                return 1;
        if (i > 0 && string[i - 1] == '$' && string[i] == '!')
                return 1;
        char state = 0;
        for (int j = 0; j < i; j++) {
                char c = string[j];
                if (c == '\\' && state != '\'') {
                        j++;
                        continue;
                }
                if (state == 0) {
                        if (c == '\'')
                                state = '\'';
                        else if (c == '"')
                                state = '"';
                } else if (state == '\'') {
                        if (c == '\'')
                                state = 0;
                } else if (state == '"') {
                        if (c == '"')
                                state = 0;
                }
        }
        return state == '\'';
}

int evil_history_pre_process(shell* nonnull sh, const char* nonnull line, int print_changes,
                             char* nullable* nonnull out)
{
        *out = NULL;
        sync_histchars(sh);
        history_inhibit_expansion_function = hist_inhibit_expansion;
        history_no_expand_chars = " \t\n\r=;&|()<>";
        if (!shell_option_on(sh, "histexpand")) {
                *out = xstrdup(line);
                return 0;
        }
        if (history_expansion_char == 0 ||
            (!strchr(line, history_expansion_char) &&
             !strchr(line, history_subst_char))) {
                *out = xstrdup(line);
                return 0;
        }
        char* nullable value = NULL;
        int expanded = history_expand(line, &value);
        if (expanded < 0) {
                const char* nullable msg = value ? value : "event not found";
                if (print_changes)
                        warnx_("%s", msg);
                if (shell_shopt_on(sh, "histreedit")) {
                        evil_readline_reedit(line);
                        free(value);
                        return -2;
                }
                free(value);
                return -1;
        }
        if (expanded == 2) {
                if (print_changes && value)
                        fprintf(stderr, "%s\n", value);
                free(value);
                return -1;
        }
        if (!value)
                value = xstrdup(line);
        if (expanded && print_changes && !shell_shopt_on(sh, "histverify"))
                fprintf(stderr, "%s\n", value);
        if (expanded && shell_shopt_on(sh, "histverify")) {
                evil_readline_reedit(value);
                free(value);
                return -2;
        }
        *out = value;
        return 0;
}

/* ---- history builtin (adapted from builtins/history.def) ---- */

static char* nullable hist_filename(shell* nonnull sh, const char* nullable arg)
{
        if (arg)
                return (char*)arg;
        return (char*)hist_var(sh, "HISTFILE");
}

static int hist_entry_time(HIST_ENTRY* nonnull h, time_t* nonnull out)
{
        const char* ts = h->timestamp;
        if (!ts || !*ts)
                return 0;
        if (*ts == '#')
                ts++;
        if (!*ts)
                return 0;
        char* nullable end = NULL;
        errno = 0;
        long long v = strtoll(ts, &end, 10);
        if (errno || !end || *end)
                return 0;
        *out = (time_t)v;
        return 1;
}

static void hist_time_string(HIST_ENTRY* nonnull h, const char* nonnull fmt, strbuf* nonnull b)
{
        time_t t;
        char buf[128];
        if (hist_entry_time(h, &t) && fmt) {
                struct tm* nullable tm = localtime(&t);
                if (tm && strftime(buf, sizeof(buf), fmt, tm) > 0) {
                        sb_puts(b, buf);
                        return;
                }
        }
        if (h->timestamp && *h->timestamp) {
                sb_puts(b, h->timestamp[0] == '#' ? h->timestamp + 1 : h->timestamp);
                return;
        }
        sb_puts(b, "??");
}

int evil_history_command(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int flags = 0;
        enum { HF_A = 1,
               HF_C = 2,
               HF_D = 4,
               HF_N = 8,
               HF_P = 16,
               HF_R = 32,
               HF_S = 64,
               HF_W = 128 };
        const char* nullable delarg = NULL;
        int i = 1;
        for (; i < argc; i++) {
                const char* nonnull a = argv[i];
                if (!strcmp(a, "--")) {
                        i++;
                        break;
                }
                if (a[0] != '-' || !a[1] || a[1] == '-')
                        break;
                for (const char* nonnull q = a + 1; *q; q++) {
                        char c = *q;
                        if (c == 'd') {
                                flags |= HF_D;
                                const char* nullable val = q[1] ? q + 1 : NULL;
                                if (!val) {
                                        if (i + 1 >= argc) {
                                                warnx_("history: -d: option requires an argument");
                                                return 2;
                                        }
                                        val = argv[++i];
                                }
                                delarg = val;
                                break;
                        }
                        switch (c) {
                        case 'a':
                                flags |= HF_A;
                                break;
                        case 'c':
                                flags |= HF_C;
                                break;
                        case 'n':
                                flags |= HF_N;
                                break;
                        case 'p':
                                flags |= HF_P;
                                break;
                        case 'r':
                                flags |= HF_R;
                                break;
                        case 's':
                                flags |= HF_S;
                                break;
                        case 'w':
                                flags |= HF_W;
                                break;
                        default:
                                warnx_("history: -%c: invalid option", c);
                                fputs("history: usage: history [-c] [-d offset] [n] or history -anrw [filename] or history -ps arg [arg...]\n", stderr);
                                return 2;
                        }
                }
        }
        int opt = flags & (HF_A | HF_R | HF_W | HF_N);
        if (opt && opt != HF_A && opt != HF_R && opt != HF_W && opt != HF_N) {
                warnx_("history: cannot use more than one of -anrw");
                return 1;
        }
        if (flags & HF_C) {
                clear_history();
                history_lines_this_session = 0;
                if (i >= argc)
                        return 0;
        }
        if (flags & HF_S) {
                if (i < argc) {
                        if (history_lines_this_session > 0 && hist_last_line_pushed == 0 &&
                            hist_last_line_added) {
                                HIST_ENTRY* nullable old = remove_history(history_length - 1);
                                if (old)
                                        free_history_entry(old);
                                if (history_lines_this_session > 0)
                                        history_lines_this_session--;
                        }
                        strbuf b;
                        sb_init(&b);
                        for (int k = i; k < argc; k++) {
                                if (k > i)
                                        sb_putc(&b, ' ');
                                sb_puts(&b, argv[k]);
                        }
                        char* nonnull s = sb_finish(&b);
                        evil_history_add_command(sh, s, 1);
                        free(s);
                        hist_last_line_pushed = 1;
                }
                return 0;
        }
        if (flags & HF_P) {
                if (i >= argc)
                        return 0;
                if (history_lines_this_session > 0 && hist_last_line_pushed == 0 &&
                    hist_last_line_added) {
                        HIST_ENTRY* nullable old = remove_history(history_length - 1);
                        if (old)
                                free_history_entry(old);
                        if (history_lines_this_session > 0)
                                history_lines_this_session--;
                }
                int result = 0;
                for (; i < argc; i++) {
                        char* nullable out = NULL;
                        int r = history_expand(argv[i], &out);
                        if (r < 0) {
                                warnx_("history: %s: history expansion failed", argv[i]);
                                result = 1;
                        } else if (out) {
                                puts(out);
                        }
                        free(out);
                }
                fflush(stdout);
                return result;
        }
        if ((flags & HF_D) && delarg) {
                const char* nonnull ds = delarg;
                const char* nullable dash = strchr(ds[0] == '-' ? ds + 1 : ds, '-');
                if (dash) {
                        char* nonnull cp = xstrdup(ds);
                        char* nonnull p = cp + (ds[0] == '-' ? 1 : 0) +
                                          (dash - (ds[0] == '-' ? ds + 1 : ds));
                        *p++ = '\0';
                        intmax_t start = 0, end = 0;
                        if (!hist_valid_number(cp, &start) || !hist_valid_number(p, &end)) {
                                free(cp);
                                warnx_("history: %s: history position out of range", ds);
                                return 1;
                        }
                        if (cp[0] == '-' && start < 0)
                                start = history_length + start;
                        else if (start > 0)
                                start -= history_base;
                        if (p[0] == '-' && end < 0)
                                end = history_length + end;
                        else if (end > 0)
                                end -= history_base;
                        free(cp);
                        if (start < 0 || start >= history_length || end < 0 ||
                            end >= history_length) {
                                warnx_("history: %s: history position out of range", delarg);
                                return 1;
                        }
                        if (start > end) {
                                intmax_t t = start;
                                start = end;
                                end = t;
                        }
                        int count = (int)(end - start + 1);
                        for (int k = 0; k < count; k++) {
                                HIST_ENTRY* nullable old = remove_history((int)start);
                                if (old)
                                        free_history_entry(old);
                                if (history_lines_this_session > 0)
                                        history_lines_this_session--;
                        }
                        if (where_history() > history_length)
                                history_set_pos(history_length);
                        return 0;
                }
                intmax_t off = 0;
                if (!hist_valid_number(ds, &off)) {
                        warnx_("history: %s: invalid number", ds);
                        return 1;
                }
                int idx;
                if (ds[0] == '-' && off < 0)
                        idx = history_length + (int)off;
                else if (off < history_base || off >= history_base + history_length) {
                        warnx_("history: %s: history position out of range", ds);
                        return 1;
                } else
                        idx = (int)(off - history_base);
                if (idx < 0 || idx >= history_length) {
                        warnx_("history: %s: history position out of range", ds);
                        return 1;
                }
                HIST_ENTRY* nullable old = remove_history(idx);
                if (old)
                        free_history_entry(old);
                if (history_lines_this_session > 0)
                        history_lines_this_session--;
                if (where_history() > history_length)
                        history_set_pos(history_length);
                return 0;
        }
        if ((flags & (HF_A | HF_R | HF_W | HF_N)) == 0) {
                /* display history (optionally last N) */
                int have_limit = i < argc;
                intmax_t limit = -1;
                if (have_limit && !hist_valid_number(argv[i], &limit)) {
                        warnx_("history: %s: numeric argument required", argv[i]);
                        return 2;
                }
                if (have_limit && limit < 0)
                        limit = -limit;
                HIST_ENTRY* nullable* nullable hlist = history_list();
                if (hlist) {
                        int total = 0;
                        while (hlist[total])
                                total++;
                        int start = 0;
                        if (have_limit && limit >= 0 && limit < total)
                                start = total - (int)limit;
                        const char* nullable tf = hist_var(sh, "HISTTIMEFORMAT");
                        for (int k = start; k < total; k++) {
                                strbuf tb;
                                sb_init(&tb);
                                if (tf && *tf) {
                                        hist_time_string(hlist[k], tf, &tb);
                                }
                                char* nullable ts = tb.len ? sb_finish(&tb) : NULL;
                                if (!ts) {
                                        sb_free(&tb);
                                        ts = NULL;
                                }
                                printf("%5d%c %s%s\n", k + history_base,
                                       hlist[k]->data ? '*' : ' ', ts ? ts : "",
                                       hlist[k]->line ? hlist[k]->line : "");
                                free(ts);
                        }
                }
                fflush(stdout);
                return 0;
        }
        const char* nullable filename = hist_filename(sh, i < argc ? argv[i] : NULL);
        if (!filename || !*filename) {
                if (i < argc)
                        warnx_("history: empty filename");
                else
                        warnx_("history: HISTFILE: parameter null or not set");
                return 1;
        }
        sync_histsize(sh);
        if (flags & (HF_A | HF_W))
                hist_sync_write_timestamps(sh);
        int result = 0;
        if (flags & HF_A) {
                if (history_lines_this_session > 0) {
                        hist_ensure_file(filename);
                        result = append_history(history_lines_this_session, filename);
                        history_lines_in_file += history_lines_this_session;
                        history_lines_this_session = 0;
                }
        } else if (flags & HF_W) {
                result = write_history(filename);
                history_lines_in_file = history_lines_written_to_file;
        } else if (flags & HF_R) {
                result = read_history(filename);
                history_lines_in_file = history_lines_read_from_file;
        } else if (flags & HF_N) {
                using_history();
                result = read_history_range(filename, history_lines_in_file, -1);
                using_history();
                history_lines_in_file = history_lines_read_from_file;
        }
        if (result)
                warnx_("history: %s: %s", filename, strerror(result));
        return result ? 1 : 0;
}

/* ---- fc builtin (adapted from builtins/fc.def) ---- */

static char* nullable fc_entry_line(HIST_ENTRY * nullable * nullable hlist, int idx)
{
        if (!hlist || idx < 0)
                return NULL;
        int n = 0;
        while (hlist[n])
                n++;
        if (idx >= n || !hlist[idx])
                return NULL;
        return hlist[idx]->line;
}

static int fc_last_visible(HIST_ENTRY * nullable * nullable hlist)
{
        if (!hlist)
                return -1;
        int n = 0;
        while (hlist[n])
                n++;
        return n - 1 - (hist_last_line_added ? 1 : 0);
}

static int fc_gethnum(const char* nullable command, HIST_ENTRY * nullable * nullable hlist,
                      int last_visible, int first_mode)
{
        if (!hlist)
                return -1;
        if (!command)
                return last_visible;
        int sign = 1;
        const char* nonnull s = command;
        if (*s == '-') {
                sign = -1;
                s++;
        }
        if (*s >= '0' && *s <= '9') {
                intmax_t n = 0;
                while (*s >= '0' && *s <= '9') {
                        n = n * 10 + (*s - '0');
                        s++;
                }
                if (*s)
                        return -2;
                if (sign < 0) {
                        int idx = last_visible + 1 + (int)(-n);
                        if (idx < 0)
                                return first_mode ? 0 : last_visible;
                        return idx;
                }
                if (n == 0)
                        return last_visible;
                int idx = (int)(n - history_base);
                if (idx < 0)
                        return first_mode ? 0 : last_visible;
                if (idx > last_visible)
                        return first_mode ? 0 : last_visible;
                return idx;
        }
        size_t clen = strlen(command);
        for (int idx = last_visible; idx >= 0; idx--) {
                const char* nullable line = fc_entry_line(hlist, idx);
                if (line && !strncmp(line, command, clen))
                        return idx;
        }
        return -3;
}

static char* nonnull fc_dosubs(const char* nonnull command, char* nullable* nonnull pats,
                               char* nullable* nonnull reps, int nsubs)
{
        char* nonnull cur = xstrdup(command);
        for (int k = 0; k < nsubs; k++) {
                const char* nonnull pat = pats[k];
                const char* nonnull rep = reps[k];
                if (!*pat)
                        continue;
                strbuf b;
                sb_init(&b);
                const char* nonnull p = cur;
                size_t patlen = strlen(pat);
                for (;;) {
                        const char* nullable pos = strstr(p, pat);
                        if (!pos) {
                                sb_puts(&b, p);
                                break;
                        }
                        sb_putn(&b, p, (size_t)(pos - p));
                        sb_puts(&b, rep);
                        p = pos + patlen;
                }
                free(cur);
                cur = sb_finish(&b);
        }
        return cur;
}

static int fc_arg_is_number(const char* nonnull s)
{
        if (*s == '-')
                s++;
        if (!*s)
                return 0;
        for (; *s; s++)
                if (*s < '0' || *s > '9')
                        return 0;
        return 1;
}

static void fc_replace_last(shell* nonnull sh, const char* nonnull command)
{
        if (history_length > 0) {
                HIST_ENTRY* nullable old = remove_history(history_length - 1);
                if (old)
                        free_history_entry(old);
                if (history_lines_this_session > 0)
                        history_lines_this_session--;
        }
        hist_last_line_added = 0;
        evil_history_add_command(sh, command, 1);
}

int evil_fc_command(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int numbering = 1;
        int reverse = 0, listing = 0, execute = 0;
        const char* nullable ename = NULL;
        int i = 1;
        for (; i < argc; i++) {
                const char* nonnull a = argv[i];
                if (!strcmp(a, "--")) {
                        i++;
                        break;
                }
                if (a[0] != '-' || !a[1] || a[1] == '-')
                        break;
                if (fc_arg_is_number(a))
                        break;
                for (const char* nonnull q = a + 1; *q; q++) {
                        char c = *q;
                        if (c == 'e') {
                                const char* nullable val = q[1] ? q + 1 : NULL;
                                if (!val) {
                                        if (i + 1 >= argc) {
                                                warnx_("fc: -e: option requires an argument");
                                                return 2;
                                        }
                                        val = argv[++i];
                                }
                                ename = val;
                                break;
                        }
                        switch (c) {
                        case 'n':
                                numbering = 0;
                                break;
                        case 'l':
                                listing = 1;
                                break;
                        case 'r':
                                reverse = 1;
                                break;
                        case 's':
                                execute = 1;
                                break;
                        default:
                                warnx_("fc: -%c: invalid option", c);
                                fputs("fc: usage: fc [-e ename] [-lnr] [first] [last] or fc -s [pat=rep] [command]\n", stderr);
                                return 2;
                        }
                }
        }
        if (ename && ename[0] == '-' && !ename[1])
                execute = 1;
        if (execute) {
                int nsubs = 0;
                char* nullable* nullable pats = NULL;
                char* nullable* nullable reps = NULL;
                while (i < argc && strchr(argv[i], '=')) {
                        char* nonnull eq = strchr(argv[i], '=');
                        *eq = '\0';
                        pats = xrealloc(pats, (size_t)(nsubs + 1) * sizeof(*pats));
                        reps = xrealloc(reps, (size_t)(nsubs + 1) * sizeof(*reps));
                        pats[nsubs] = argv[i];
                        reps[nsubs] = eq + 1;
                        nsubs++;
                        i++;
                }
                HIST_ENTRY* nullable* nullable hlist = history_list();
                int last = fc_last_visible(hlist);
                int idx = fc_gethnum(i < argc ? argv[i] : NULL, hlist, last, 0);
                if (idx < 0) {
                        for (int k = 0; k < nsubs; k++)
                                ;
                        free(pats);
                        free(reps);
                        warnx_("fc: no command found");
                        return 1;
                }
                const char* nullable line = fc_entry_line(hlist, idx);
                if (!line) {
                        free(pats);
                        free(reps);
                        warnx_("fc: no command found");
                        return 1;
                }
                char* nonnull cmd = fc_dosubs(line, pats, reps, nsubs);
                free(pats);
                free(reps);
                fprintf(stderr, "%s\n", cmd);
                fc_replace_last(sh, cmd);
                int st = sh_run_top(sh, cmd, 1);
                free(cmd);
                return st;
        }
        HIST_ENTRY* nullable* nullable hlist = history_list();
        if (!hlist)
                return 0;
        int total = 0;
        while (hlist[total])
                total++;
        int last_visible = fc_last_visible(hlist);
        int first_mode = 1;
        int histbeg, histend;
        if (i < argc) {
                histbeg = fc_gethnum(argv[i], hlist, last_visible, first_mode);
                i++;
                if (i < argc)
                        histend = fc_gethnum(argv[i], hlist, last_visible, 0);
                else if (histbeg == last_visible)
                        histend = listing ? last_visible : histbeg;
                else
                        histend = listing ? last_visible : histbeg;
        } else if (listing) {
                histend = last_visible;
                histbeg = histend - 16 + 1;
                if (histbeg < 0)
                        histbeg = 0;
        } else {
                histbeg = histend = last_visible;
        }
        if (histbeg < 0 || histend < 0 || histbeg == -2 || histend == -2 ||
            histbeg == -3 || histend == -3) {
                warnx_("fc: history specification out of range");
                return 1;
        }
        if (histend < histbeg) {
                int t = histend;
                histend = histbeg;
                histbeg = t;
                reverse = 1;
        }
        if (listing) {
                for (int k = reverse ? histend : histbeg; reverse ? k >= histbeg : k <= histend;
                     reverse ? k-- : k++) {
                        const char* nullable line = fc_entry_line(hlist, k);
                        if (!line)
                                continue;
                        if (numbering)
                                printf("%d", k + history_base);
                        if (sh->opts.posix)
                                fputs("\t", stdout);
                        else
                                printf("\t%c", hlist[k]->data ? '*' : ' ');
                        printf("%s\n", line);
                }
                fflush(stdout);
                return 0;
        }
        if (hist_last_line_added) {
                HIST_ENTRY* nullable old = remove_history(history_length - 1);
                if (old)
                        free_history_entry(old);
                if (history_lines_this_session > 0)
                        history_lines_this_session--;
                hist_last_line_added = 0;
                hlist = history_list();
                last_visible = fc_last_visible(hlist);
                if (histend > last_visible)
                        histend = last_visible;
                if (histbeg > last_visible)
                        histbeg = last_visible;
        }
        char dir[PATH_MAX];
        const char* nullable tmpdir = hist_var(sh, "TMPDIR");
        if (!tmpdir || !*tmpdir)
                tmpdir = getenv("TMPDIR");
        snprintf(dir, sizeof(dir), "%s", tmpdir && *tmpdir ? tmpdir : "/tmp");
        strbuf path;
        sb_init(&path);
        sb_printf(&path, "%s/evil-fc-XXXXXX", dir);
        char* nonnull fn = sb_finish(&path);
        int fd = mkstemp(fn);
        if (fd < 0) {
                warnx_("fc: %s: cannot create temp file: %s", fn, strerror(errno));
                free(fn);
                return 1;
        }
        FILE* nonnull stream = fdopen(fd, "w");
        if (!stream) {
                warnx_("fc: %s: cannot open temp file: %s", fn, strerror(errno));
                close(fd);
                unlink(fn);
                free(fn);
                return 1;
        }
        for (int k = reverse ? histend : histbeg; reverse ? k >= histbeg : k <= histend;
             reverse ? k-- : k++) {
                const char* nullable line = fc_entry_line(hlist, k);
                if (line)
                        fprintf(stream, "%s\n", line);
        }
        fclose(stream);
        const char* nullable editor = ename;
        if (!editor)
                editor = hist_var(sh, "FCEDIT");
        if (!editor || !*editor)
                editor = hist_var(sh, "EDITOR");
        if (!editor || !*editor)
                editor = "vi";
        strbuf cmd;
        sb_init(&cmd);
        char* nonnull qfn = sh_quote_single(fn);
        sb_printf(&cmd, "%s %s", editor, qfn);
        free(qfn);
        char* nonnull editcmd = sb_finish(&cmd);
        int retval = sh_run_top(sh, editcmd, 1);
        free(editcmd);
        if (retval != 0) {
                unlink(fn);
                free(fn);
                return 1;
        }
        FILE* nullable inf = fopen(fn, "r");
        if (!inf) {
                unlink(fn);
                free(fn);
                return 1;
        }
        strbuf text;
        sb_init(&text);
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), inf)) > 0)
                sb_putn(&text, buf, n);
        fclose(inf);
        unlink(fn);
        free(fn);
        char* nonnull body = sb_finish(&text);
        int save_verbose = sh->opts.verbose;
        sh->opts.verbose = 1;
        retval = sh_run_top(sh, body, 0);
        sh->opts.verbose = save_verbose;
        if (shell_option_on(sh, "history") && *body)
                evil_history_add_command(sh, body, 0);
        free(body);
        return retval;
}

#else
void evil_history_preinit(shell* nonnull sh)
{
        (void)sh;
}
void evil_history_init(shell* nonnull sh)
{
        (void)sh;
}
void evil_history_save(shell* nonnull sh)
{
        (void)sh;
}
void evil_history_add_command(shell* nonnull sh, const char* nonnull line, int force)
{
        (void)sh;
        (void)line;
        (void)force;
}
int evil_history_pre_process(shell* nonnull sh, const char* nonnull line, int print_changes,
                             char* nullable* nonnull out)
{
        (void)sh;
        (void)print_changes;
        *out = xstrdup(line);
        return 0;
}
int evil_history_command(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        (void)sh;
        (void)argc;
        (void)argv;
        warnx_("history: history not supported");
        return 1;
}
int evil_fc_command(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        (void)sh;
        (void)argc;
        (void)argv;
        warnx_("fc: history not supported");
        return 1;
}
#endif
