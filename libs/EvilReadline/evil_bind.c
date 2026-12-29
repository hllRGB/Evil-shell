// vim: set sw=8 ts=8 et:
#include "evil_readline.h"

#include "builtins.h"
#include "exec.h"
#include "var.h"

#if defined(HAVE_READLINE)
#include <readline/history.h>
#include <readline/keymaps.h>
#include <readline/readline.h>

#ifndef KEYMAP_TO_FUNCTION
#define KEYMAP_TO_FUNCTION(x) ((rl_command_func_t*)(void*)(x))
#endif
#ifndef FUNCTION_TO_KEYMAP
#define FUNCTION_TO_KEYMAP(map, key) ((Keymap)((map)[key].function))
#endif
#ifndef ISMACR
#define ISMACR 2
#endif

#define BIND_LFLAG 0x0001
#define BIND_FFLAG 0x0002
#define BIND_QFLAG 0x0004
#define BIND_UFLAG 0x0008
#define BIND_MFLAG 0x0010
#define BIND_RFLAG 0x0020
#define BIND_VFLAG 0x0040
#define BIND_PFLAG 0x0080
#define BIND_VVFLAG 0x0100
#define BIND_PPFLAG 0x4000
#define BIND_SFLAG 0x0200
#define BIND_SSFLAG 0x0400
#define BIND_XFLAG 0x1000
#define BIND_XXFLAG 0x2000

static Keymap emacs_std_cmd_xmap;
static Keymap vi_insert_cmd_xmap;
static Keymap vi_movement_cmd_xmap;

static void init_unix_command_map(void)
{
        if (emacs_std_cmd_xmap)
                return;
        emacs_std_cmd_xmap = rl_make_bare_keymap();
        emacs_std_cmd_xmap[CTRL('X')].type = ISKMAP;
        emacs_std_cmd_xmap[CTRL('X')].function = KEYMAP_TO_FUNCTION(rl_make_bare_keymap());
        emacs_std_cmd_xmap[ESC].type = ISKMAP;
        emacs_std_cmd_xmap[ESC].function = KEYMAP_TO_FUNCTION(rl_make_bare_keymap());
        vi_insert_cmd_xmap = rl_make_bare_keymap();
        vi_movement_cmd_xmap = rl_make_bare_keymap();
}

static Keymap get_cmd_xmap_from_keymap(Keymap kmap)
{
        init_unix_command_map();
        if (kmap == emacs_standard_keymap)
                return emacs_std_cmd_xmap;
        if (kmap == emacs_meta_keymap)
                return FUNCTION_TO_KEYMAP(emacs_std_cmd_xmap, ESC);
        if (kmap == emacs_ctlx_keymap)
                return FUNCTION_TO_KEYMAP(emacs_std_cmd_xmap, CTRL('X'));
        if (kmap == vi_insertion_keymap)
                return vi_insert_cmd_xmap;
        if (kmap == vi_movement_keymap)
                return vi_movement_cmd_xmap;
        return NULL;
}

static int rl_char_offset(int byte)
{
        if (byte <= 0)
                return 0;
        int count = 0;
        for (int i = 0; i < byte && rl_line_buffer[i]; i++)
                if (((unsigned char)rl_line_buffer[i] & 0xc0) != 0x80)
                        count++;
        return count;
}

static int rl_byte_offset(int chars)
{
        if (chars <= 0)
                return 0;
        int i = 0, count = 0;
        while (rl_line_buffer[i] && count < chars) {
                i++;
                while (((unsigned char)rl_line_buffer[i] & 0xc0) == 0x80)
                        i++;
                count++;
        }
        return i > rl_end ? rl_end : i;
}

/* If NEW_LINE differs from rl_line_buffer, make it the current line while
 * preserving a single undo step (bashline.c:maybe_make_readline_line). */
static void maybe_make_readline_line(const char* nullable new_line)
{
        if (new_line && strcmp(new_line, rl_line_buffer) != 0) {
                rl_point = rl_end;
                rl_add_undo(UNDO_BEGIN, 0, 0, NULL);
                rl_delete_text(0, rl_point);
                rl_point = rl_end = rl_mark = 0;
                rl_insert_text(new_line);
                rl_add_undo(UNDO_END, 0, 0, NULL);
        }
}

static void set_rl_shell_var(shell* nonnull sh, const char* nonnull name,
                             const char* nonnull value)
{
        var* nonnull v = var_set(sh->scope, name);
        free(v->value);
        v->value = xstrdup(value);
        v->attrs |= V_EXPORT;
}

static void set_rl_shell_int(shell* nonnull sh, const char* nonnull name, int value)
{
        char buf[32];
        snprintf(buf, sizeof(buf), "%d", value);
        set_rl_shell_var(sh, name, buf);
}

static int evil_execute_unix_command(int count, int key)
{
        (void)key;
        const char* nonnull kseq = rl_executing_keyseq ? rl_executing_keyseq : "";
        size_t kslen = (size_t)rl_key_sequence_length;
        if (count != 1 || rl_explicit_arg) {
                int i = rl_trim_arg_from_keyseq(kseq, kslen, rl_get_keymap());
                if (i > 0) {
                        kseq += i;
                        kslen -= (size_t)i;
                }
        }
        Keymap cmd_xmap = get_cmd_xmap_from_keymap(rl_get_keymap());
        if (!cmd_xmap) {
                rl_crlf();
                warnx_("bash_execute_unix_command: cannot find keymap for command");
                rl_forced_update_display();
                return 1;
        }
        int type = 0;
        rl_command_func_t* nullable fn = rl_function_of_keyseq_len(kseq, kslen, cmd_xmap, &type);
        char* nullable cmd = (char*)(void*)fn;
        if (type == ISKMAP) {
                Keymap sub = (Keymap)(void*)fn;
                int t2 = sub[ANYOTHERKEY].type;
                if (t2 == ISMACR)
                        cmd = (char*)(void*)sub[ANYOTHERKEY].function;
                type = t2;
        }
        if (!cmd || type != ISMACR) {
                rl_crlf();
                warnx_("bash_execute_unix_command: cannot find keymap for command");
                rl_forced_update_display();
                return 1;
        }
        const char* nullable ce = rl_get_termcap("ce");
        if (ce) {
                rl_clear_visible_line();
                fflush(rl_outstream);
        } else {
                rl_crlf();
        }
        shell* nullable sh = sh_current();
        if (!sh)
                return 1;
        set_rl_shell_var(sh, "READLINE_LINE", rl_line_buffer ? rl_line_buffer : "");
        set_rl_shell_int(sh, "READLINE_POINT", rl_char_offset(rl_point));
        set_rl_shell_int(sh, "READLINE_MARK", rl_char_offset(rl_mark));
        if (count != 1 || rl_explicit_arg)
                set_rl_shell_int(sh, "READLINE_ARGUMENT", count);

        rl_clear_signals();
        int r = sh_run_top(sh, cmd, 1);
        rl_set_signals();
        int exiting = sh->xs.exn_kind == EXN_EXIT;

        const char* nullable vline = var_get_str(sh->scope, "READLINE_LINE");
        maybe_make_readline_line(vline ? vline : "");
        const char* nullable vpoint = var_get_str(sh->scope, "READLINE_POINT");
        if (vpoint) {
                intmax_t v = 0;
                if (sh_parse_int(vpoint, 10, INT_MIN, INT_MAX, &v))
                        rl_point = rl_byte_offset((int)v);
        }
        const char* nullable vmark = var_get_str(sh->scope, "READLINE_MARK");
        if (vmark) {
                intmax_t v = 0;
                if (sh_parse_int(vmark, 10, INT_MIN, INT_MAX, &v))
                        rl_mark = rl_byte_offset((int)v);
        }
        const char* nonnull names[] = {"READLINE_LINE", "READLINE_POINT", "READLINE_MARK",
                                       "READLINE_ARGUMENT"};
        for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); k++)
                var_remove(sh->scope, names[k]);

        if (exiting) {
                rl_done = 1;
                return 0;
        }
        if (ce && r != 124)
                rl_redraw_prompt_last_line();
        else
                rl_forced_update_display();
        return 0;
}

static void print_unix_command(const char* nonnull kseq, const char* nonnull value,
                               int readable, const char* nullable prefix)
{
        if (readable)
                fprintf(rl_outstream, "\"%s%s\" \"%s\"\n", prefix ? prefix : "", kseq,
                        value ? value : "");
        else
                fprintf(rl_outstream, "%s%s outputs %s\n", prefix ? prefix : "", kseq,
                        value ? value : "");
}

static int print_unix_command_map(void)
{
        Keymap save = rl_get_keymap();
        Keymap cmd_xmap = get_cmd_xmap_from_keymap(save);
        if (!cmd_xmap)
                return 0;
        rl_set_keymap(cmd_xmap);
        rl_macro_print_func_t* old_printer = rl_macro_display_hook;
        rl_macro_display_hook = print_unix_command;
        rl_macro_dumper(1);
        rl_macro_display_hook = old_printer;
        rl_set_keymap(save);
        return 0;
}

static int is_bind_whitespace(int c)
{
        return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static int isolate_sequence(const char* nonnull string, int ind, int need_dquote,
                            int* nullable startp)
{
        int i = ind;
        while (string[i] && is_bind_whitespace((unsigned char)string[i]))
                i++;
        if (need_dquote && string[i] != '"') {
                warnx_("bind: %s: first non-whitespace character is not `\"'", string);
                return -1;
        }
        int delim = (string[i] == '"' || string[i] == '\'') ? string[i] : 0;
        if (startp)
                *startp = delim ? i + 1 : i;
        if (delim)
                i++;
        int passc = 0;
        for (; string[i]; i++) {
                int c = (unsigned char)string[i];
                if (passc) {
                        passc = 0;
                        continue;
                }
                if (c == '\\') {
                        passc = 1;
                        continue;
                }
                if (c == delim)
                        break;
        }
        if (delim && string[i] != delim) {
                warnx_("bind: no closing `%c' in %s", delim, string);
                return -1;
        }
        return i;
}

static char* nullable bind_substring(const char* nonnull s, int start, int end)
{
        if (end < start)
                end = start;
        size_t n = (size_t)(end - start);
        char* nonnull r = xmalloc(n + 1);
        memcpy(r, s + start, n);
        r[n] = '\0';
        return r;
}

static int bind_keyseq_to_unix_command(const char* nonnull line)
{
        Keymap kmap = rl_get_keymap();
        int kstart = 0;
        int i = isolate_sequence(line, 0, 1, &kstart);
        if (i < 0)
                return -1;
        char* nonnull kseq = bind_substring(line, kstart, i);
        while (line[i] && line[i] != ':' && !is_bind_whitespace((unsigned char)line[i]))
                i++;
        if (line[i] != ':' && !is_bind_whitespace((unsigned char)line[i])) {
                warnx_("bind: %s: missing separator", line);
                free(kseq);
                return -1;
        }
        int translate = line[i] != ':';
        i = isolate_sequence(line, i + 1, translate, &kstart);
        if (i < 0) {
                free(kseq);
                return -1;
        }
        char* nonnull value = bind_substring(line, kstart, i);
        Keymap cmd_xmap = get_cmd_xmap_from_keymap(kmap);
        if (!cmd_xmap) {
                warnx_("bind: cannot bind command in this keymap");
                free(kseq);
                free(value);
                return -1;
        }
        if (translate)
                rl_macro_bind(kseq, value, cmd_xmap);
        else
                rl_generic_bind(ISMACR, kseq, value, cmd_xmap);
        rl_bind_keyseq_in_map(kseq, evil_execute_unix_command, kmap);
        free(kseq);
        return 0;
}

static int unbind_unix_command(const char* nonnull kseq)
{
        Keymap cmd_xmap = get_cmd_xmap_from_keymap(rl_get_keymap());
        if (!cmd_xmap)
                return 0;
        if (rl_bind_keyseq_in_map(kseq, (rl_command_func_t*)NULL, cmd_xmap) != 0) {
                warnx_("bind: `%s': cannot unbind in command keymap", kseq);
                return 0;
        }
        return 1;
}

static int query_bindings(const char* nonnull name)
{
        rl_command_func_t* nullable function = rl_named_function(name);
        if (!function) {
                warnx_("bind: `%s': unknown function name", name);
                return 1;
        }
        char* nullable* nullable keyseqs = rl_invoking_keyseqs(function);
        if (!keyseqs) {
                printf("%s is not bound to any keys.\n", name);
                return 1;
        }
        printf("%s can be invoked via ", name);
        int j;
        for (j = 0; j < 5 && keyseqs[j]; j++)
                printf("\"%s\"%s", keyseqs[j], keyseqs[j + 1] ? ", " : ".\n");
        if (keyseqs[j])
                puts("...");
        for (j = 0; keyseqs[j]; j++)
                free(keyseqs[j]);
        free(keyseqs);
        return 0;
}

static int unbind_command(const char* nonnull name)
{
        rl_command_func_t* nullable function = rl_named_function(name);
        if (!function) {
                warnx_("bind: `%s': unknown function name", name);
                return 1;
        }
        rl_unbind_function_in_map(function, rl_get_keymap());
        return 0;
}

static int unbind_keyseq(const char* nonnull seq)
{
        char* nonnull kseq = xmalloc(2 * strlen(seq) + 1);
        int kslen = 0;
        if (rl_translate_keyseq(seq, kseq, &kslen)) {
                free(kseq);
                warnx_("bind: `%s': cannot unbind", seq);
                return 1;
        }
        int type = 0;
        rl_command_func_t* nullable f =
            rl_function_of_keyseq_len(kseq, (size_t)kslen, (Keymap)NULL, &type);
        if (!f) {
                free(kseq);
                return 0;
        }
        if (type == ISKMAP) {
                Keymap sub = (Keymap)(void*)f;
                f = sub[ANYOTHERKEY].function;
        }
        if (rl_bind_keyseq(seq, (rl_command_func_t*)NULL) != 0) {
                free(kseq);
                warnx_("bind: `%s': cannot unbind", seq);
                return 1;
        }
        if ((void*)f == (void*)evil_execute_unix_command)
                unbind_unix_command(seq);
        free(kseq);
        return 0;
}

int evil_bind_command(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        if (!evil_readline_is_enabled()) {
                warnx_("bind: line editing not supported");
                return 1;
        }
        if (!shell_option_on(sh, "emacs") && !shell_option_on(sh, "vi"))
                warnx_("bind: warning: line editing not enabled");
        evil_readline_init();
        int flags = 0;
        const char* nullable initfile = NULL;
        const char* nullable map_name = NULL;
        const char* nullable fun_name = NULL;
        const char* nullable unbind_name = NULL;
        const char* nullable remove_seq = NULL;
        const char* nullable cmd_seq = NULL;
        int i = 1;
        for (; i < argc; i++) {
                const char* nonnull a = argv[i];
                if (!strcmp(a, "--")) {
                        i++;
                        break;
                }
                if (a[0] != '-' || !a[1])
                        break;
                for (const char* nonnull q = a + 1; *q; q++) {
                        char c = *q;
                        if (c == 'f' || c == 'q' || c == 'u' || c == 'm' || c == 'r' ||
                            c == 'x') {
                                const char* nullable val = q[1] ? q + 1 : NULL;
                                if (!val) {
                                        if (i + 1 >= argc) {
                                                warnx_("bind: -%c: option requires an argument", c);
                                                return 2;
                                        }
                                        val = argv[++i];
                                }
                                switch (c) {
                                case 'f':
                                        flags |= BIND_FFLAG;
                                        initfile = val;
                                        break;
                                case 'q':
                                        flags |= BIND_QFLAG;
                                        fun_name = val;
                                        break;
                                case 'u':
                                        flags |= BIND_UFLAG;
                                        unbind_name = val;
                                        break;
                                case 'm':
                                        flags |= BIND_MFLAG;
                                        map_name = val;
                                        break;
                                case 'r':
                                        flags |= BIND_RFLAG;
                                        remove_seq = val;
                                        break;
                                case 'x':
                                        flags |= BIND_XFLAG;
                                        cmd_seq = val;
                                        break;
                                }
                                break;
                        }
                        switch (c) {
                        case 'l':
                                flags |= BIND_LFLAG;
                                break;
                        case 'v':
                                flags |= BIND_VFLAG;
                                break;
                        case 'p':
                                flags |= BIND_PFLAG;
                                break;
                        case 'V':
                                flags |= BIND_VVFLAG;
                                break;
                        case 'P':
                                flags |= BIND_PPFLAG;
                                break;
                        case 's':
                                flags |= BIND_SFLAG;
                                break;
                        case 'S':
                                flags |= BIND_SSFLAG;
                                break;
                        case 'X':
                                flags |= BIND_XXFLAG;
                                break;
                        default:
                                warnx_("bind: -%c: invalid option", c);
                                fputs("bind: usage: bind [-lpsvPSVX] [-m keymap] [-f filename] "
                                      "[-q name] [-u name] [-r keyseq] [-x keyseq:shell-command] "
                                      "[keyseq:readline-function or readline-command]\n",
                                      stderr);
                                return 2;
                        }
                }
        }
        Keymap kmap = NULL;
        Keymap saved_keymap = NULL;
        int return_code = 0;
        if ((flags & BIND_MFLAG) && map_name) {
                kmap = rl_get_keymap_by_name(map_name);
                if (!kmap) {
                        warnx_("bind: `%s': invalid keymap name", map_name);
                        return 1;
                }
                saved_keymap = rl_get_keymap();
                rl_set_keymap(kmap);
        }
        FILE* nullable old_out = rl_outstream;
        rl_outstream = stdout;
        if (flags & BIND_LFLAG)
                rl_list_funmap_names();
        if (flags & BIND_PFLAG) {
                if (i >= argc) {
                        rl_function_dumper(1);
                } else if (!(flags & BIND_PPFLAG)) {
                        for (int k = i; k < argc; k++)
                                rl_print_keybinding(argv[k], kmap, 1);
                }
        }
        if (flags & BIND_PPFLAG) {
                if (i >= argc)
                        rl_function_dumper(0);
                else
                        for (int k = i; k < argc; k++)
                                rl_print_keybinding(argv[k], kmap, 0);
        }
        if (flags & BIND_SFLAG)
                rl_macro_dumper(1);
        if (flags & BIND_SSFLAG)
                rl_macro_dumper(0);
        if (flags & BIND_VFLAG)
                rl_variable_dumper(1);
        if (flags & BIND_VVFLAG)
                rl_variable_dumper(0);
        if ((flags & BIND_FFLAG) && initfile) {
                if (rl_read_init_file(initfile) != 0) {
                        warnx_("bind: %s: cannot read: %s", initfile, strerror(errno));
                        return_code = 1;
                }
        }
        if ((flags & BIND_QFLAG) && fun_name)
                return_code = query_bindings(fun_name);
        if ((flags & BIND_UFLAG) && unbind_name)
                return_code = unbind_command(unbind_name);
        if ((flags & BIND_RFLAG) && remove_seq) {
                return_code = unbind_keyseq(remove_seq);
                goto done;
        }
        if (flags & BIND_XFLAG)
                return_code = bind_keyseq_to_unix_command(cmd_seq ? cmd_seq : "");
        if (flags & BIND_XXFLAG)
                return_code = print_unix_command_map();
        for (; i < argc; i++) {
                rl_parse_and_bind(argv[i]);
        }
done:
        if (saved_keymap)
                rl_set_keymap(saved_keymap);
        rl_outstream = old_out;
        return return_code < 0 ? 1 : return_code;
}
#else
int evil_bind_command(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        (void)sh;
        (void)argc;
        (void)argv;
        warnx_("bind: line editing not supported");
        return 1;
}
#endif
