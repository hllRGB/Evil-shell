// vim: set sw=8 ts=8 et:
#include "evil_readline.h"

#include "brace.h"
#include "builtins.h"
#include "exec.h"
#include "expand.h"
#include "parser.h"
#include "pattern.h"
#include "shell.h"
#include "var.h"

#if defined(HAVE_READLINE)
#include <readline/history.h>
#include <readline/readline.h>
#endif

#define CA_ALIAS (1ul << 0)

#define CA_ARRAYVAR (1ul << 1)

#define CA_BINDING (1ul << 2)

#define CA_BUILTIN (1ul << 3)

#define CA_COMMAND (1ul << 4)

#define CA_DIRECTORY (1ul << 5)

#define CA_DISABLED (1ul << 6)

#define CA_ENABLED (1ul << 7)

#define CA_EXPORT (1ul << 8)

#define CA_FILE (1ul << 9)

#define CA_FUNCTION (1ul << 10)

#define CA_GROUP (1ul << 11)

#define CA_HELPTOPIC (1ul << 12)

#define CA_HOSTNAME (1ul << 13)

#define CA_JOB (1ul << 14)

#define CA_KEYWORD (1ul << 15)

#define CA_RUNNING (1ul << 16)

#define CA_SERVICE (1ul << 17)

#define CA_SETOPT (1ul << 18)

#define CA_SHOPT (1ul << 19)

#define CA_SIGNAL (1ul << 20)

#define CA_STOPPED (1ul << 21)

#define CA_USER (1ul << 22)

#define CA_VARIABLE (1ul << 23)

#define COPT_DEFAULT (1ul << 1)

#define COPT_FILENAMES (1ul << 2)

#define COPT_DIRNAMES (1ul << 3)

#define COPT_NOQUOTE (1ul << 4)

#define COPT_NOSPACE (1ul << 5)

#define COPT_BASHDEFAULT (1ul << 6)

#define COPT_PLUSDIRS (1ul << 7)

#define COPT_NOSORT (1ul << 8)

#define COPT_FULLQUOTE (1ul << 9)

#define DEFAULTCMD "_DefaultCmD_"

#define EMPTYCMD "_EmptycmD_"

#define INITIALWORD "_InitialWorD_"

static comp_entry* nullable comp_table;

static compspec* nullable pcomp_curcs;

static char* nullable pcomp_curcmd;

static int comp_initialized;

static int comp_running;

static const struct comp_action_def {
        const char* nonnull name;
        unsigned long flag;
        char opt;
} comp_actions[] = {
    {"alias", CA_ALIAS, 'a'},
    {"arrayvar", CA_ARRAYVAR, 0},
    {"binding", CA_BINDING, 0},
    {"builtin", CA_BUILTIN, 'b'},
    {"command", CA_COMMAND, 'c'},
    {"directory", CA_DIRECTORY, 'd'},
    {"disabled", CA_DISABLED, 0},
    {"enabled", CA_ENABLED, 0},
    {"export", CA_EXPORT, 'e'},
    {"file", CA_FILE, 'f'},
    {"function", CA_FUNCTION, 0},
    {"helptopic", CA_HELPTOPIC, 0},
    {"hostname", CA_HOSTNAME, 0},
    {"group", CA_GROUP, 'g'},
    {"job", CA_JOB, 'j'},
    {"keyword", CA_KEYWORD, 'k'},
    {"running", CA_RUNNING, 0},
    {"service", CA_SERVICE, 's'},
    {"setopt", CA_SETOPT, 0},
    {"shopt", CA_SHOPT, 0},
    {"signal", CA_SIGNAL, 0},
    {"stopped", CA_STOPPED, 0},
    {"user", CA_USER, 'u'},
    {"variable", CA_VARIABLE, 'v'},
    {NULL, 0, 0},
};

static const struct comp_option_def {
        const char* nonnull name;
        unsigned long flag;
} comp_options[] = {
    {"bashdefault", COPT_BASHDEFAULT},
    {"default", COPT_DEFAULT},
    {"dirnames", COPT_DIRNAMES},
    {"filenames", COPT_FILENAMES},
    {"fullquote", COPT_FULLQUOTE},
    {"noquote", COPT_NOQUOTE},
    {"nosort", COPT_NOSORT},
    {"nospace", COPT_NOSPACE},
    {"plusdirs", COPT_PLUSDIRS},
    {NULL, 0},
};

/* ================= small helpers ================= */

static void compspec_free(compspec* nullable cs)
{
        if (!cs)
                return;
        free(cs->globpat);
        free(cs->words);
        free(cs->prefix);
        free(cs->suffix);
        free(cs->funcname);
        free(cs->command);
        free(cs->filterpat);
        cs->globpat = cs->words = cs->prefix = cs->suffix = NULL;
        cs->funcname = cs->command = cs->filterpat = NULL;
}

static void compspec_copy_into(compspec* nonnull dst, const compspec* nonnull src)
{
        dst->actions = src->actions;
        dst->options = src->options;
        dst->globpat = src->globpat ? xstrdup(src->globpat) : NULL;
        dst->words = src->words ? xstrdup(src->words) : NULL;
        dst->prefix = src->prefix ? xstrdup(src->prefix) : NULL;
        dst->suffix = src->suffix ? xstrdup(src->suffix) : NULL;
        dst->funcname = src->funcname ? xstrdup(src->funcname) : NULL;
        dst->command = src->command ? xstrdup(src->command) : NULL;
        dst->filterpat = src->filterpat ? xstrdup(src->filterpat) : NULL;
}

static comp_entry* nullable comp_find(const char* nonnull name)
{
        for (comp_entry* nullable e = comp_table; e; e = e->next)
                if (!strcmp(e->name, name))
                        return e;
        return NULL;
}

static int comp_insert(const char* nonnull name, const compspec* nonnull src)
{
        comp_entry* nullable e = comp_find(name);
        if (e) {
                compspec_free(&e->cs);
                compspec_copy_into(&e->cs, src);
                return 1;
        }
        comp_entry* nonnull n = xcalloc(1, sizeof(*n));
        n->name = xstrdup(name);
        compspec_copy_into(&n->cs, src);
        /* append: complete -p follows our own definition order */
        comp_entry* nullable* nonnull pp = &comp_table;
        while (*pp)
                pp = &(*pp)->next;
        *pp = n;
        return 1;
}

static int comp_remove(const char* nonnull name)
{
        comp_entry* nullable* nonnull pp = &comp_table;
        while (*pp) {
                comp_entry* nonnull e = *pp;
                if (!strcmp(e->name, name)) {
                        *pp = e->next;
                        free(e->name);
                        compspec_free(&e->cs);
                        free(e);
                        return 1;
                }
                pp = &e->next;
        }
        return 0;
}

static void comp_flush(void)
{
        while (comp_table) {
                comp_entry* nullable n = comp_table->next;
                free(comp_table->name);
                compspec_free(&comp_table->cs);
                free(comp_table);
                comp_table = n;
        }
}

static int action_index(const char* nonnull name)
{
        for (int i = 0; comp_actions[i].name; i++)
                if (!strcmp(comp_actions[i].name, name))
                        return i;
        return -1;
}

static unsigned long action_opt(char c)
{
        for (int i = 0; comp_actions[i].name; i++)
                if (comp_actions[i].opt == c)
                        return comp_actions[i].flag;
        return 0;
}

static int option_index(const char* nonnull name)
{
        for (int i = 0; comp_options[i].name; i++)
                if (!strcmp(comp_options[i].name, name))
                        return i;
        return -1;
}

static int comp_prefix(const char* nonnull cand, const char* nonnull word)
{
        return !*word || !strncmp(cand, word, strlen(word));
}

static char* nonnull comp_dequote(const char* nonnull s)
{
        strbuf b;
        sb_init(&b);
        for (; *s; s++) {
                if (*s == '\\' && s[1]) {
                        s++;
                        sb_putc(&b, *s);
                } else if (*s == '\'' || *s == '"') {
                        continue;
                } else {
                        sb_putc(&b, *s);
                }
        }
        return sb_finish(&b);
}

static void comp_push_copy(strvec* nonnull out, const char* nonnull s)
{
        sv_push(out, xstrdup(s));
}

static void comp_sort_unique(strvec* nonnull v)
{
        if (v->len > 1)
                qsort(v->v, v->len, sizeof(char*), str_ptr_cmp);
        size_t w = 0;
        for (size_t r = 0; r < v->len; r++) {
                if (w && !strcmp(v->v[w - 1], v->v[r])) {
                        free(v->v[r]);
                        continue;
                }
                v->v[w++] = v->v[r];
        }
        v->len = w;
        if (v->v)
                v->v[v->len] = NULL;
}

static void comp_append_filtered(strvec* nonnull out, strvec* nonnull src,
                                 const char* nonnull word)
{
        for (size_t i = 0; i < src->len; i++)
                if (comp_prefix(src->v[i], word))
                        comp_push_copy(out, src->v[i]);
}

static char* nonnull comp_quote_sh(const char* nonnull s)
{
        strbuf b;
        sb_init(&b);
        sb_putc(&b, '\'');
        for (const char* nonnull p = s; *p; p++) {
                if (*p == '\'')
                        sb_puts(&b, "'\\''");
                else
                        sb_putc(&b, *p);
        }
        sb_putc(&b, '\'');
        return sb_finish(&b);
}

/* ================= line/word splitting ================= */

static int is_comp_break_char(const char* nonnull breaks, char c)
{
        return c && strchr(breaks, c) != NULL;
}

/* Skip a balanced $(...), ${...}, $((...)), `...`, or quoted string starting at *IP.
 * Returns after the closing delimiter; advances at least one byte. */
static void comp_skip_balanced(const char* nonnull s, size_t* nonnull ip)
{
        size_t i = *ip;
        char c = s[i];
        if (c == '\'') {
                i++;
                while (s[i] && s[i] != '\'')
                        i++;
                if (s[i])
                        i++;
                *ip = i;
                return;
        }
        if (c == '"' || c == '`') {
                char q = c;
                i++;
                while (s[i] && s[i] != q) {
                        if (s[i] == '\\' && s[i + 1])
                                i += 2;
                        else
                                i++;
                }
                if (s[i])
                        i++;
                *ip = i;
                return;
        }
        if (c == '$') {
                if (s[i + 1] == '\'') {
                        i += 2;
                        while (s[i] && s[i] != '\'') {
                                if (s[i] == '\\' && s[i + 1])
                                        i += 2;
                                else
                                        i++;
                        }
                        if (s[i])
                                i++;
                        *ip = i;
                        return;
                }
                if (s[i + 1] == '(' || s[i + 1] == '{') {
                        int open = s[i + 1];
                        int close = open == '(' ? ')' : '}';
                        int depth = 1;
                        i += 2;
                        while (s[i] && depth > 0) {
                                if (s[i] == '\\' && s[i + 1]) {
                                        i += 2;
                                        continue;
                                }
                                if (s[i] == '\'' || s[i] == '"' || s[i] == '`') {
                                        comp_skip_balanced(s, &i);
                                        continue;
                                }
                                if (s[i] == '$' && (s[i + 1] == '(' || s[i + 1] == '{')) {
                                        comp_skip_balanced(s, &i);
                                        continue;
                                }
                                if (s[i] == open)
                                        depth++;
                                else if (s[i] == close)
                                        depth--;
                                i++;
                        }
                        *ip = i;
                        return;
                }
        }
        *ip = i + 1;
}

/* Split a raw shell word list (-W) into raw tokens, quotes preserved. */
static void split_raw_words(const char* nonnull s, strvec* nonnull out)
{
        size_t i = 0;
        while (s[i]) {
                while (s[i] && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n'))
                        i++;
                if (!s[i])
                        break;
                size_t start = i;
                while (s[i]) {
                        char c = s[i];
                        if (c == ' ' || c == '\t' || c == '\n')
                                break;
                        if (c == '\\' && s[i + 1]) {
                                i += 2;
                                continue;
                        }
                        if (c == '\'' || c == '"' || c == '`' ||
                            (c == '$' && (s[i + 1] == '\'' || s[i + 1] == '(' ||
                                          s[i + 1] == '{'))) {
                                comp_skip_balanced(s, &i);
                                continue;
                        }
                        i++;
                }
                sv_push(out, xstrndup(s + start, i - start));
        }
}

static void comp_word_push(strvec* nonnull words, const char* nonnull line,
                           size_t start, size_t end, size_t point, int* nonnull cword)
{
        int idx = (int)words->len;
        sv_push(words, xstrndup(line + start, end - start));
        if (start < point && point <= end)
                *cword = idx;
}

/* Break line into COMP_WORDS-style tokens using COMP_WORDBREAKS. */
static void split_comp_words(const char* nonnull line, size_t len, size_t point,
                             const char* nonnull breaks, strvec* nonnull words,
                             int* nonnull cword)
{
        size_t i = 0;
        int cur = -1;
        int ended_break = 0;
        while (i < len) {
                while (i < len && (line[i] == ' ' || line[i] == '\t' || line[i] == '\n')) {
                        i++;
                        ended_break = 1;
                }
                if (i >= len)
                        break;
                char c = line[i];
                if (c == '\'' || c == '"' || c == '`' ||
                    (c == '$' && (line[i + 1] == '\'' || line[i + 1] == '(' ||
                                  line[i + 1] == '{'))) {
                        size_t start = i;
                        comp_skip_balanced(line, &i);
                        comp_word_push(words, line, start, i, point, &cur);
                        ended_break = 0;
                        continue;
                }
                if (c == '\\' && i + 1 < len) {
                        size_t start = i;
                        i += 2;
                        while (i < len && line[i] != ' ' && line[i] != '\t' && line[i] != '\n' &&
                               !is_comp_break_char(breaks, line[i])) {
                                if (line[i] == '\\' && i + 1 < len)
                                        i += 2;
                                else if (line[i] == '\'' || line[i] == '"' || line[i] == '`' ||
                                         (line[i] == '$' && (line[i + 1] == '\'' ||
                                                             line[i + 1] == '(' ||
                                                             line[i + 1] == '{')))
                                        comp_skip_balanced(line, &i);
                                else
                                        i++;
                        }
                        comp_word_push(words, line, start, i, point, &cur);
                        ended_break = 0;
                        continue;
                }
                if (is_comp_break_char(breaks, c)) {
                        comp_word_push(words, line, i, i + 1, point, &cur);
                        i++;
                        ended_break = 1;
                        continue;
                }
                size_t start = i;
                while (i < len) {
                        c = line[i];
                        if (c == ' ' || c == '\t' || c == '\n')
                                break;
                        if (c == '\\' && i + 1 < len) {
                                i += 2;
                                continue;
                        }
                        if (c == '\'' || c == '"' || c == '`' ||
                            (c == '$' && (line[i + 1] == '\'' || line[i + 1] == '(' ||
                                          line[i + 1] == '{'))) {
                                comp_skip_balanced(line, &i);
                                continue;
                        }
                        if (is_comp_break_char(breaks, c))
                                break;
                        i++;
                }
                if (i > start)
                        comp_word_push(words, line, start, i, point, &cur);
                if (i < len)
                        ended_break = is_comp_break_char(breaks, line[i]) ? 1 : 0;
                else
                        ended_break = 0;
        }
        if (point == len && (words->len == 0 || ended_break)) {
                sv_push(words, xstrdup(""));
                cur = (int)words->len - 1;
        }
        if (words->len == 0) {
                sv_push(words, xstrdup(""));
                cur = 0;
        }
        if (cur >= 0)
                *cword = cur;
        else
                *cword = (int)words->len - 1;
}

static int comp_char_offset(const char* nonnull s, int byte_off)
{
        int count = 0;
        for (int i = 0; i < byte_off && s[i]; i++)
                if (((unsigned char)s[i] & 0xc0) != 0x80)
                        count++;
        return count;
}

/* shell-ish token with byte offsets, quotes preserved */

static void line_toks_free(line_toks* nonnull t)
{
        for (size_t i = 0; i < t->len; i++)
                free(t->v[i].text);
        free(t->v);
        memset(t, 0, sizeof(*t));
}

static void line_toks_push(line_toks* nonnull t, const char* nonnull s, size_t start, size_t end)
{
        if (t->len == t->cap) {
                t->cap = t->cap ? t->cap * 2 : 8;
                t->v = xrealloc(t->v, t->cap * sizeof(*t->v));
        }
        t->v[t->len].text = xstrndup(s + start, end - start);
        t->v[t->len].start = start;
        t->v[t->len].end = end;
        t->len++;
}

static int is_cmd_sep(char c)
{
        return c == ';' || c == '|' || c == '&' || c == '(' || c == ')' || c == '\n';
}

static int is_line_space(char c)
{
        return c == ' ' || c == '\t' || c == '\r';
}

/* tokenize [from,len) into simple command words, stopping at separators */
static void split_shell_tokens(const char* nonnull s, size_t len, size_t from,
                               line_toks* nonnull out)
{
        size_t i = from;
        while (i < len) {
                while (i < len && (is_line_space(s[i]) || s[i] == '\n'))
                        i++;
                if (i >= len || is_cmd_sep(s[i]))
                        break;
                if (s[i] == '<' || s[i] == '>') {
                        /* skip redirection operator and its target */
                        while (i < len && (s[i] == '<' || s[i] == '>' || s[i] == '&'))
                                i++;
                        while (i < len && is_line_space(s[i]))
                                i++;
                        while (i < len && !is_line_space(s[i]) && !is_cmd_sep(s[i]) &&
                               s[i] != '<' && s[i] != '>') {
                                if (s[i] == '\\' && i + 1 < len)
                                        i += 2;
                                else if (s[i] == '\'' || s[i] == '"' || s[i] == '`' ||
                                         (s[i] == '$' && (s[i + 1] == '\'' ||
                                                          s[i + 1] == '(' ||
                                                          s[i + 1] == '{')))
                                        comp_skip_balanced(s, &i);
                                else
                                        i++;
                        }
                        continue;
                }
                size_t start = i;
                while (i < len) {
                        char c = s[i];
                        if (is_line_space(c) || c == '\n' || is_cmd_sep(c) || c == '<' || c == '>')
                                break;
                        if (c == '\\' && i + 1 < len) {
                                i += 2;
                                continue;
                        }
                        if (c == '\'' || c == '"' || c == '`' ||
                            (c == '$' && (s[i + 1] == '\'' || s[i + 1] == '(' ||
                                          s[i + 1] == '{'))) {
                                comp_skip_balanced(s, &i);
                                continue;
                        }
                        i++;
                }
                if (i > start)
                        line_toks_push(out, s, start, i);
        }
}

static int tok_is_assignment(const char* nonnull t)
{
        const char* nullable eq = strchr(t, '=');
        if (!eq || eq == t)
                return 0;
        size_t n = (size_t)(eq - t);
        if (!((t[0] >= 'A' && t[0] <= 'Z') || (t[0] >= 'a' && t[0] <= 'z') || t[0] == '_'))
                return 0;
        for (size_t i = 1; i < n; i++)
                if (!((t[i] >= 'A' && t[i] <= 'Z') || (t[i] >= 'a' && t[i] <= 'z') ||
                      (t[i] >= '0' && t[i] <= '9') || t[i] == '_'))
                        return 0;
        return 1;
}

static size_t find_cmd_start(const char* nonnull line, size_t point)
{
        size_t seg = 0;
        for (size_t i = 0; i < point && line[i];) {
                char c = line[i];
                if (c == '\\' && line[i + 1]) {
                        i += 2;
                        continue;
                }
                if (c == '\'' || c == '"' || c == '`' ||
                    (c == '$' && (line[i + 1] == '\'' || line[i + 1] == '(' ||
                                  line[i + 1] == '{'))) {
                        comp_skip_balanced(line, &i);
                        continue;
                }
                if (is_cmd_sep(c))
                        seg = i + 1;
                i++;
        }
        return seg;
}

static void analyze_command_line(const char* nonnull line, size_t len, int start,
                                 int end, cmd_context* nonnull ctx)
{
        (void)end;
        memset(ctx, 0, sizeof(*ctx));
        size_t seg = find_cmd_start(line, (size_t)(start > 0 ? start : 0));
        line_toks toks = {0};
        split_shell_tokens(line, len, seg, &toks);
        int cmd_idx = -1;
        int cur_idx = -1;
        for (size_t i = 0; i < toks.len; i++) {
                if ((int)toks.v[i].start <= start && start <= (int)toks.v[i].end) {
                        cur_idx = (int)i;
                        break;
                }
                if ((int)toks.v[i].start > start) {
                        cur_idx = (int)i;
                        break;
                }
        }
        if (cur_idx < 0)
                cur_idx = (int)toks.len;
        for (size_t i = 0; i < toks.len; i++) {
                if (tok_is_assignment(toks.v[i].text))
                        continue;
                cmd_idx = (int)i;
                break;
        }
        if (cmd_idx >= 0) {
                ctx->cmdname = comp_dequote(toks.v[cmd_idx].text);
                ctx->has_command = 1;
                ctx->in_command_position = (cur_idx == cmd_idx ||
                                            (start <= (int)toks.v[cmd_idx].end &&
                                             start >= (int)toks.v[cmd_idx].start));
        } else {
                ctx->in_command_position = 1;
        }
        line_toks_free(&toks);
}

/* dequoted current action word for matching; file globbing keeps raw word */
static int comp_word_is_whitespace_only(const char* nonnull line, int start)
{
        for (int i = 0; i < start; i++)
                if (!is_line_space(line[i]) && line[i] != '\n')
                        return 0;
        return 1;
}

/* ================= action generators ================= */

static void collect_vars(shell* nonnull sh, int mode, const char* nonnull word, strvec* nonnull out)
{
        strvec names;
        sv_init(&names);
        for (var_scope* nullable s = sh->scope; s; s = s->parent) {
                for (size_t i = 0; i < s->nbuckets; i++) {
                        for (var* nullable v = s->buckets[i]; v; v = v->next) {
                                if (mode == 1 && !(v->attrs & V_EXPORT))
                                        continue;
                                if (mode == 2 && !(v->attrs & (V_ARRAY | V_ASSOC)))
                                        continue;
                                comp_push_copy(&names, v->name);
                        }
                }
        }
        comp_sort_unique(&names);
        comp_append_filtered(out, &names, word);
        sv_free(&names);
}

static void collect_functions(shell* nonnull sh, const char* nonnull word, strvec* nonnull out)
{
        strvec names;
        sv_init(&names);
        for (func_entry* nullable f = sh->cmds.functions; f; f = f->next)
                comp_push_copy(&names, f->name);
        comp_sort_unique(&names);
        comp_append_filtered(out, &names, word);
        sv_free(&names);
}

static void collect_aliases(const char* nonnull word, strvec* nonnull out)
{
        strvec names;
        sv_init(&names);
        sh_alias_all_names(&names);
        comp_sort_unique(&names);
        comp_append_filtered(out, &names, word);
        sv_free(&names);
}

static void collect_builtins(shell* nonnull sh, int mode, const char* nonnull word,
                             strvec* nonnull out)
{
        strvec names;
        sv_init(&names);
        if (mode == 2) {
                for (size_t i = 0; i < sh->cmds.disabled.len; i++)
                        comp_push_copy(&names, sh->cmds.disabled.v[i]);
        } else {
                sh_builtin_all_names(&names);
                if (mode == 1) {
                        size_t w = 0;
                        for (size_t i = 0; i < names.len; i++) {
                                if (!find_builtin(sh, names.v[i])) {
                                        free(names.v[i]);
                                        continue;
                                }
                                names.v[w++] = names.v[i];
                        }
                        names.len = w;
                        if (names.v)
                                names.v[w] = NULL;
                }
        }
        comp_sort_unique(&names);
        comp_append_filtered(out, &names, word);
        sv_free(&names);
}

static void collect_hostnames(shell* nonnull sh, const char* nonnull word, strvec* nonnull out)
{
        const char* nullable hf = var_get_str(sh->scope, "HOSTFILE");
        const char* nonnull path = (hf && *hf) ? hf : "/etc/hosts";
        FILE* nullable f = fopen(path, "r");
        if (!f && hf && *hf && strcmp(path, "/etc/hosts"))
                f = fopen("/etc/hosts", "r");
        if (!f)
                return;
        char* nullable line = NULL;
        size_t cap = 0;
        ssize_t n;
        while ((n = getline(&line, &cap, f)) >= 0) {
                char* nullable hash = strchr(line, '#');
                if (hash)
                        *hash = '\0';
                char* nullable sv = NULL;
                char* nonnull tok = strtok_r(line, " \t\r\n", &sv);
                if (!tok)
                        continue;
                /* first field is an address; remaining fields are host names */
                while ((tok = strtok_r(NULL, " \t\r\n", &sv))) {
                        if (comp_prefix(tok, word))
                                comp_push_copy(out, tok);
                }
        }
        free(line);
        fclose(f);
}

static void collect_file_field(const char* nonnull path, const char* nonnull word,
                               strvec* nonnull out, int service_mode)
{
        FILE* nullable f = fopen(path, "r");
        if (!f)
                return;
        char* nullable line = NULL;
        size_t cap = 0;
        while (getline(&line, &cap, f) >= 0) {
                if (!service_mode) {
                        char* nullable colon = strchr(line, ':');
                        if (colon)
                                *colon = '\0';
                        else {
                                char* nullable nl = strpbrk(line, "\r\n");
                                if (nl)
                                        *nl = '\0';
                        }
                        if (comp_prefix(line, word))
                                comp_push_copy(out, line);
                        continue;
                }
                char* nullable hash = strchr(line, '#');
                if (hash)
                        *hash = '\0';
                char* nullable sv = NULL;
                char* nonnull tok = strtok_r(line, " \t\r\n", &sv);
                if (!tok)
                        continue;
                /* /etc/services: name port/proto [aliases...] */
                if (comp_prefix(tok, word))
                        comp_push_copy(out, tok);
                char* nullable port = strtok_r(NULL, " \t\r\n", &sv);
                if (!port)
                        continue;
                while ((tok = strtok_r(NULL, " \t\r\n", &sv))) {
                        if (comp_prefix(tok, word))
                                comp_push_copy(out, tok);
                }
        }
        free(line);
        fclose(f);
}

static void collect_jobs(shell* nonnull sh, int mode, const char* nonnull word, strvec* nonnull out)
{
        for (job* nullable j = sh->js.jobs; j; j = j->next) {
                if (mode == 0 && (j->stopped || j->done))
                        continue;
                if (mode == 1 && !j->stopped)
                        continue;
                const char* nullable cmd = j->cmd;
                if (!cmd)
                        continue;
                while (*cmd && is_line_space(*cmd))
                        cmd++;
                const char* nonnull e = cmd;
                while (*e && !is_line_space(*e) && *e != '\n')
                        e++;
                if (e == cmd)
                        continue;
                char* nonnull name = xstrndup(cmd, (size_t)(e - cmd));
                if (comp_prefix(name, word))
                        sv_push(out, name);
                else
                        free(name);
        }
}

static void collect_bindings(const char* nonnull word, strvec* nonnull out)
{
#if defined(HAVE_READLINE)
        const char** nullable names = rl_funmap_names();
        if (!names)
                return;
        strvec list;
        sv_init(&list);
        for (size_t i = 0; names[i]; i++)
                comp_push_copy(&list, names[i]);
        comp_sort_unique(&list);
        comp_append_filtered(out, &list, word);
        sv_free(&list);
#else
        (void)word;
        (void)out;
#endif
}

static void collect_path_commands(shell* nonnull sh, const char* nonnull word,
                                  strvec* nonnull out)
{
        const char* nullable path = var_get_str(sh->scope, "PATH");
        if (!path)
                path = SH_DEFAULT_PATH;
        const char* nonnull p = path;
        while (*p || p == path) {
                const char* nullable colon = strchr(p, ':');
                size_t dlen = colon ? (size_t)(colon - p) : strlen(p);
                char* nullable dir;
                if (dlen == 0)
                        dir = xstrdup(".");
                else
                        dir = xstrndup(p, dlen);
                DIR* nullable d = opendir(dir);
                if (d) {
                        struct dirent* nullable de;
                        while ((de = readdir(d))) {
                                if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
                                        continue;
                                if (!comp_prefix(de->d_name, word))
                                        continue;
                                size_t need = strlen(dir) + strlen(de->d_name) + 2;
                                char* nonnull full = xmalloc(need);
                                snprintf(full, need, "%s/%s", dir, de->d_name);
                                struct stat st;
                                if (stat(full, &st) == 0 && !S_ISDIR(st.st_mode) &&
                                    access(full, X_OK) == 0)
                                        comp_push_copy(out, de->d_name);
                                free(full);
                        }
                        closedir(d);
                }
                free(dir);
                if (!colon)
                        break;
                p = colon + 1;
        }
}

static void collect_commands(shell* nonnull sh, const char* nonnull word, strvec* nonnull out)
{
        if (strchr(word, '/')) {
                /* executable path completion */
                strvec files;
                sv_init(&files);
                /* use basic glob on the literal prefix */
                const char* nonnull slash = strrchr(word, '/');
                size_t dlen = (size_t)(slash - word) + 1;
                char* nonnull dirp = xstrndup(word, dlen);
                char* nonnull base = xstrdup(slash + 1);
                strbuf pat;
                sb_init(&pat);
                sb_puts(&pat, dirp);
                for (const char* nonnull q = base; *q; q++) {
                        if (*q == '*' || *q == '?' || *q == '[' || *q == '\\')
                                sb_putc(&pat, '\\');
                        sb_putc(&pat, *q);
                }
                sb_puts(&pat, "*");
                char* nonnull pattern = sb_finish(&pat);
                glob_t g;
                memset(&g, 0, sizeof(g));
                if (glob(pattern, 0, NULL, &g) == 0) {
                        for (size_t i = 0; i < g.gl_pathc; i++) {
                                struct stat st;
                                if (stat(g.gl_pathv[i], &st) == 0 &&
                                    !S_ISDIR(st.st_mode) && access(g.gl_pathv[i], X_OK) == 0)
                                        comp_push_copy(&files, g.gl_pathv[i]);
                        }
                        globfree(&g);
                }
                free(pattern);
                free(base);
                free(dirp);
                comp_append_filtered(out, &files, word);
                sv_free(&files);
                return;
        }
        /* a directory in the current directory is also a command candidate */
        if (*word) {
                struct stat st;
                if (stat(word, &st) == 0 && S_ISDIR(st.st_mode))
                        comp_push_copy(out, word);
        }
        /* aliases */
        strvec list;
        sv_init(&list);
        sh_alias_all_names(&list);
        comp_append_filtered(out, &list, word);
        sv_free(&list);
        /* keywords */
        sv_init(&list);
        sh_keyword_all_names(&list);
        comp_append_filtered(out, &list, word);
        sv_free(&list);
        /* functions */
        collect_functions(sh, word, out);
        /* builtins */
        collect_builtins(sh, 1, word, out);
        /* hashed commands */
        for (hashed_cmd* nullable h = sh_hash_list(sh); h; h = h->next)
                if (comp_prefix(h->name, word))
                        comp_push_copy(out, h->name);
        collect_path_commands(sh, word, out);
}

static char* nonnull expand_tilde_path(const char* nonnull path)
{
        if (path[0] != '~')
                return xstrdup(path);
        const char* nullable slash = strchr(path, '/');
        if (slash && slash == path + 1) {
                const char* nullable home = var_get_str(sh_current() ? sh_current()->scope : NULL, "HOME");
                if (!home || !*home)
                        home = getenv("HOME");
                if (!home)
                        home = "";
                strbuf b;
                sb_init(&b);
                sb_puts(&b, home);
                sb_puts(&b, slash);
                return sb_finish(&b);
        }
        if (!slash) {
                const char* nullable home = getenv("HOME");
                if (!home)
                        return xstrdup(path);
                return xstrdup(home);
        }
        size_t ulen = (size_t)(slash - path);
        char* nonnull user = xstrndup(path + 1, ulen - 1);
        struct passwd* nullable pw = getpwnam(user);
        free(user);
        if (!pw)
                return xstrdup(path);
        strbuf b;
        sb_init(&b);
        sb_puts(&b, pw->pw_dir);
        sb_puts(&b, slash);
        return sb_finish(&b);
}

static void collect_file_candidates(const char* nonnull word, int dir_only, strvec* nonnull out)
{
        const char* nullable slash = strrchr(word, '/');
        char* nonnull dirpart;
        char* nonnull base;
        char* nonnull origdir;
        if (slash) {
                dirpart = xstrndup(word, (size_t)(slash - word) + 1);
                base = xstrdup(slash + 1);
                origdir = xstrdup(dirpart);
        } else {
                dirpart = xstrdup("");
                base = xstrdup(word);
                origdir = xstrdup(".");
        }
        char* nonnull fsdir = expand_tilde_path(origdir);
        DIR* nullable d = opendir(fsdir);
        if (d) {
                struct dirent* nullable de;
                while ((de = readdir(d))) {
                        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) {
                                if (!base[0] || base[0] != '.')
                                        continue;
                        }
                        if (!comp_prefix(de->d_name, base))
                                continue;
                        size_t flen = strlen(fsdir) + strlen(de->d_name) + 2;
                        char* nonnull fullfs = xmalloc(flen);
                        if (!strcmp(fsdir, "/"))
                                snprintf(fullfs, flen, "/%s", de->d_name);
                        else
                                snprintf(fullfs, flen, "%s/%s", fsdir, de->d_name);
                        struct stat st;
                        int ok = stat(fullfs, &st) == 0 && (!dir_only || S_ISDIR(st.st_mode));
                        free(fullfs);
                        if (!ok)
                                continue;
                        size_t olen = strlen(dirpart) + strlen(de->d_name) + 1;
                        char* nonnull full = xmalloc(olen);
                        snprintf(full, olen, "%s%s", dirpart, de->d_name);
                        sv_push(out, full);
                }
                closedir(d);
        }
        free(fsdir);
        free(origdir);
        free(base);
        free(dirpart);
}

static void gen_actions(comp_ctx* nonnull cc, unsigned long actions, const char* nonnull word,
                        strvec* nonnull out)
{
        shell* nonnull sh = cc->sh;
        if (!actions)
                return;
        if (actions & CA_ALIAS)
                collect_aliases(word, out);
        if (actions & CA_ARRAYVAR)
                collect_vars(sh, 2, word, out);
        if (actions & CA_BINDING)
                collect_bindings(word, out);
        if (actions & CA_BUILTIN) {
                strvec names;
                sv_init(&names);
                sh_builtin_all_names(&names);
                comp_sort_unique(&names);
                comp_append_filtered(out, &names, word);
                sv_free(&names);
        }
        if (actions & CA_COMMAND)
                collect_commands(sh, word, out);
        if (actions & (CA_FILE | CA_DIRECTORY)) {
                cc->filename_desired = 1;
                if (actions & CA_DIRECTORY)
                        collect_file_candidates(word, 1, out);
                if (actions & CA_FILE)
                        collect_file_candidates(word, 0, out);
        }
        if (actions & CA_DISABLED)
                collect_builtins(sh, 2, word, out);
        if (actions & CA_ENABLED)
                collect_builtins(sh, 1, word, out);
        if (actions & CA_EXPORT)
                collect_vars(sh, 1, word, out);
        if (actions & CA_FUNCTION)
                collect_functions(sh, word, out);
        if (actions & CA_GROUP)
                collect_file_field("/etc/group", word, out, 0);
        if (actions & CA_HELPTOPIC) {
                strvec names;
                sv_init(&names);
                sh_help_all_topics(&names);
                comp_append_filtered(out, &names, word);
                sv_free(&names);
        }
        if (actions & CA_HOSTNAME)
                collect_hostnames(sh, word, out);
        if (actions & CA_JOB)
                collect_jobs(sh, -1, word, out);
        if (actions & CA_KEYWORD) {
                strvec names;
                sv_init(&names);
                sh_keyword_all_names(&names);
                comp_append_filtered(out, &names, word);
                sv_free(&names);
        }
        if (actions & CA_RUNNING)
                collect_jobs(sh, 0, word, out);
        if (actions & CA_SERVICE)
                collect_file_field("/etc/services", word, out, 1);
        if (actions & CA_SETOPT) {
                strvec names;
                sv_init(&names);
                sh_setopt_all_names(&names);
                comp_sort_unique(&names);
                comp_append_filtered(out, &names, word);
                sv_free(&names);
        }
        if (actions & CA_SHOPT) {
                strvec names;
                sv_init(&names);
                sh_shopt_all_names(&names);
                for (extra_opt* nullable e = sh->extra_opts; e; e = e->next)
                        if (e->kind == 0)
                                comp_push_copy(&names, e->name);
                comp_sort_unique(&names);
                comp_append_filtered(out, &names, word);
                sv_free(&names);
        }
        if (actions & CA_SIGNAL) {
                strvec names;
                sv_init(&names);
                sh_signal_all_names(&names);
                comp_append_filtered(out, &names, word);
                sv_free(&names);
        }
        if (actions & CA_STOPPED)
                collect_jobs(sh, 1, word, out);
        if (actions & CA_USER)
                collect_file_field("/etc/passwd", word, out, 0);
        if (actions & CA_VARIABLE)
                collect_vars(sh, 0, word, out);
}

static void gen_globpat_matches(const compspec* nonnull cs, strvec* nonnull out)
{
        if (!cs->globpat)
                return;
        glob_t g;
        memset(&g, 0, sizeof(g));
        if (glob(cs->globpat, 0, NULL, &g) == 0) {
                for (size_t i = 0; i < g.gl_pathc; i++)
                        comp_push_copy(out, g.gl_pathv[i]);
                globfree(&g);
        }
}

static void gen_wordlist_matches(shell* nonnull sh, const compspec* nonnull cs,
                                 const char* nonnull word, strvec* nonnull out)
{
        if (!cs->words || !*cs->words)
                return;
        strvec raw;
        sv_init(&raw);
        split_raw_words(cs->words, &raw);
        char* nullable dq = comp_dequote(word);
        for (size_t i = 0; i < raw.len; i++) {
                arena a;
                arena_init(&a);
                size_t nalt = 1;
                char* nullable* nullable alts = NULL;
                if (sh->opts.braceexpand) {
                        alts = brace_expand(&a, raw.v[i], strlen(raw.v[i]), &nalt);
                } else {
                        alts = xmalloc(sizeof(*alts));
                        alts[0] = raw.v[i];
                }
                for (size_t k = 0; k < nalt; k++) {
                        int ok = 0;
                        struct word* nullable w =
                            parser_compile_string_word(&a, alts[k], strlen(alts[k]),
                                                       sh->shopts.extglob, sh->opts.braceexpand,
                                                       WCF_TILDE | WCF_PROCSUB, &ok);
                        if (ok && w) {
                                strvec vals;
                                sv_init(&vals);
                                expand_word_ir(sh, w, XF_SPLIT | XF_GLOB | XF_TILDE, &vals);
                                comp_append_filtered(out, &vals, dq ? dq : "");
                                sv_free(&vals);
                        }
                }
                if (!sh->opts.braceexpand)
                        free(alts);
                arena_destroy(&a);
        }
        free(dq);
        sv_free(&raw);
}

static void comp_unset_var(shell* nonnull sh, const char* nonnull name)
{
        for (var_scope* nullable s = sh->scope; s; s = s->parent)
                var_remove(s, name);
}

static void comp_set_scalar(shell* nonnull sh, const char* nonnull name,
                            const char* nonnull value, int exported)
{
        var* nonnull v = var_set(sh->scope, name);
        if (v->attrs & V_ARRAY)
                var_array_clear(v);
        if (v->attrs & V_ASSOC)
                var_assoc_clear(v);
        v->attrs &= ~(V_ARRAY | V_ASSOC);
        free(v->value);
        v->value = xstrdup(value);
        if (exported)
                v->attrs |= V_EXPORT;
}

static void comp_set_array(shell* nonnull sh, const char* nonnull name,
                           const strvec* nonnull values)
{
        var* nonnull v = var_set(sh->scope, name);
        if (v->attrs & V_ASSOC)
                var_assoc_clear(v);
        if (v->attrs & V_ARRAY)
                var_array_clear(v);
        free(v->value);
        v->value = NULL;
        v->attrs |= V_ARRAY;
        v->attrs &= ~V_ASSOC;
        for (size_t i = 0; i < values->len; i++)
                var_array_set(v, i, values->v[i]);
}

/* break-split words for COMP_WORDS */
static char** nullable comp_break_words(shell* nonnull sh, const char* nonnull line,
                                        size_t len, size_t point, int* nonnull cword,
                                        strvec* nonnull store)
{
        const char* nullable wb = var_get_str(sh->scope, "COMP_WORDBREAKS");
        const char* nonnull breaks = (wb && *wb) ? wb : " \t\n\"'@><=;|&(:";
        split_comp_words(line, len, point, breaks, store, cword);
        return NULL;
}

static void gen_function_matches(comp_ctx* nonnull cc, const compspec* nonnull cs,
                                 const char* nonnull word, strvec* nonnull out)
{
        shell* nonnull sh = cc->sh;
        if (!cs->funcname)
                return;
        if (!sh_find_function(sh, cs->funcname)) {
                warnx_("completion: function `%s' not found", cs->funcname);
                return;
        }
        const char* nonnull line = cc->line ? cc->line : "";
        size_t len = strlen(line);
        strvec words;
        sv_init(&words);
        int cword = 0;
        if (cc->is_compgen)
                cword = -1;
        else
                comp_break_words(sh, line, len, (size_t)cc->point, &cword, &words);
        comp_set_scalar(sh, "COMP_LINE", line, 0);
        char pbuf[32];
        snprintf(pbuf, sizeof(pbuf), "%d", comp_char_offset(line, cc->point));
        comp_set_scalar(sh, "COMP_POINT", pbuf, 0);
        snprintf(pbuf, sizeof(pbuf), "%d", cc->comp_type);
        comp_set_scalar(sh, "COMP_TYPE", pbuf, 0);
        snprintf(pbuf, sizeof(pbuf), "%d", cc->comp_key);
        comp_set_scalar(sh, "COMP_KEY", pbuf, 0);
        snprintf(pbuf, sizeof(pbuf), "%d", cword);
        comp_set_scalar(sh, "COMP_CWORD", pbuf, 0);
        comp_set_array(sh, "COMP_WORDS", &words);
        const char* nonnull prev =
            (cword > 0 && (size_t)(cword - 1) < words.len) ? words.v[cword - 1] : "";
        char* av[4];
        av[0] = (char*)cs->funcname;
        av[1] = (char*)cc->cmdname;
        av[2] = (char*)word;
        av[3] = (char*)prev;
        compspec* nullable oldcs = pcomp_curcs;
        char* nullable oldcmd = pcomp_curcmd;
        if (!cc->is_compgen) {
                pcomp_curcs = (compspec*)cs;
                const char* nonnull cn = cc->compspec_name
                                             ? cc->compspec_name
                                             : (cc->cmdname[0] ? cc->cmdname : "");
                pcomp_curcmd = xstrdup(cn);
                comp_running++;
        }
        (void)sh_run_argv(sh, 4, av, 0);
        if (!cc->is_compgen) {
                comp_running--;
                pcomp_curcs = oldcs;
                free(pcomp_curcmd);
                pcomp_curcmd = oldcmd;
        }
        var* nullable rep = var_find(sh->scope, "COMPREPLY");
        if (rep) {
                if (rep->attrs & V_ARRAY) {
                        var_array_iter it;
                        intmax_t idx;
                        char* nonnull val;
                        var_array_iter_init(&it, rep);
                        while (var_array_iter_next(&it, &idx, &val))
                                comp_push_copy(out, val);
                } else if (rep->value) {
                        comp_push_copy(out, rep->value);
                }
        }
        comp_unset_var(sh, "COMPREPLY");
        comp_unset_var(sh, "COMP_WORDS");
        comp_unset_var(sh, "COMP_CWORD");
        comp_unset_var(sh, "COMP_LINE");
        comp_unset_var(sh, "COMP_POINT");
        comp_unset_var(sh, "COMP_TYPE");
        comp_unset_var(sh, "COMP_KEY");
        sv_free(&words);
}

#if defined(HAVE_READLINE)
static char* nullable capture_command_output(shell* nonnull sh, const char* nonnull command)
{
        int fds[2];
        if (pipe(fds) < 0)
                return NULL;
        fflush(stdout);
        pid_t pid = fork();
        if (pid < 0) {
                close(fds[0]);
                close(fds[1]);
                return NULL;
        }
        if (pid == 0) {
                close(fds[0]);
                dup2(fds[1], STDOUT_FILENO);
                close(fds[1]);
                int st = sh_run_string_input(sh, command);
                fflush(stdout);
                _exit(st);
        }
        close(fds[1]);
        strbuf b;
        sb_init(&b);
        char buf[4096];
        ssize_t n;
        while ((n = read(fds[0], buf, sizeof(buf))) > 0)
                sb_putn(&b, buf, (size_t)n);
        close(fds[0]);
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
                ;
        return sb_finish(&b);
}

static void split_command_output(char* nonnull text, strvec* nonnull out)
{
        strbuf cur;
        sb_init(&cur);
        int have = 0;
        for (char* nonnull p = text; *p; p++) {
                if (*p == '\\' && p[1] == '\n') {
                        p++;
                        continue;
                }
                if (*p == '\n') {
                        if (have || cur.len)
                                sv_push(out, sb_finish(&cur));
                        else
                                sb_free(&cur);
                        sb_init(&cur);
                        have = 0;
                } else {
                        sb_putc(&cur, *p);
                        have = 1;
                }
        }
        if (cur.len)
                sv_push(out, sb_finish(&cur));
        else
                sb_free(&cur);
}
#endif

static void gen_command_matches(comp_ctx* nonnull cc, const compspec* nonnull cs,
                                const char* nonnull word, strvec* nonnull out)
{
#if defined(HAVE_READLINE)
        shell* nonnull sh = cc->sh;
        if (!cs->command)
                return;
        const char* nonnull line = cc->line ? cc->line : "";
        size_t len = strlen(line);
        strvec words;
        sv_init(&words);
        int cword = 0;
        if (cc->is_compgen)
                cword = -1;
        else
                comp_break_words(sh, line, len, (size_t)cc->point, &cword, &words);
        comp_set_scalar(sh, "COMP_LINE", line, 1);
        char pbuf[32];
        snprintf(pbuf, sizeof(pbuf), "%d", comp_char_offset(line, cc->point));
        comp_set_scalar(sh, "COMP_POINT", pbuf, 1);
        snprintf(pbuf, sizeof(pbuf), "%d", cc->comp_type);
        comp_set_scalar(sh, "COMP_TYPE", pbuf, 1);
        snprintf(pbuf, sizeof(pbuf), "%d", cc->comp_key);
        comp_set_scalar(sh, "COMP_KEY", pbuf, 1);
        const char* nonnull prev = (cword > 0 && cword - 1 < (int)words.len)
                                       ? words.v[cword - 1]
                                       : "";
        char* qcmd = comp_quote_sh(cc->cmdname);
        char* qword = comp_quote_sh(word);
        char* qprev = comp_quote_sh(prev);
        strbuf script;
        sb_init(&script);
        sb_puts(&script, cs->command);
        sb_putc(&script, ' ');
        sb_puts(&script, qcmd);
        sb_putc(&script, ' ');
        sb_puts(&script, qword);
        sb_putc(&script, ' ');
        sb_puts(&script, qprev);
        char* nonnull cmdline = sb_finish(&script);
        compspec* nullable oldcs = pcomp_curcs;
        char* nullable oldcmd = pcomp_curcmd;
        if (!cc->is_compgen) {
                pcomp_curcs = (compspec*)cs;
                const char* nonnull cn = cc->compspec_name
                                             ? cc->compspec_name
                                             : (cc->cmdname[0] ? cc->cmdname : "");
                pcomp_curcmd = xstrdup(cn);
                comp_running++;
        }
        char* nullable output = capture_command_output(sh, cmdline);
        if (!cc->is_compgen) {
                comp_running--;
                pcomp_curcs = oldcs;
                free(pcomp_curcmd);
                pcomp_curcmd = oldcmd;
        }
        if (output) {
                split_command_output(output, out);
                free(output);
        }
        free(cmdline);
        free(qcmd);
        free(qword);
        free(qprev);
        comp_unset_var(sh, "COMP_LINE");
        comp_unset_var(sh, "COMP_POINT");
        comp_unset_var(sh, "COMP_TYPE");
        comp_unset_var(sh, "COMP_KEY");
        sv_free(&words);
#else
        (void)cc;
        (void)cs;
        (void)word;
        (void)out;
#endif
}

static int comp_filter_matches(strvec* nonnull list, const char* nonnull filterpat,
                               const char* nonnull word)
{
        if (!filterpat || !*filterpat)
                return 0;
        (void)word;
        /* expand unescaped & to the current word */
        strbuf patb;
        sb_init(&patb);
        for (const char* nonnull p = filterpat; *p; p++) {
                if (*p == '\\' && p[1] == '&') {
                        sb_putc(&patb, '&');
                        p++;
                } else if (*p == '&') {
                        sb_puts(&patb, word);
                } else {
                        sb_putc(&patb, *p);
                }
        }
        char* nonnull pat = sb_finish(&patb);
        int neg = pat[0] == '!';
        const char* nonnull body = neg ? pat + 1 : pat;
        size_t plen = strlen(body);
        unsigned char* nonnull qmask = xcalloc(plen + 1, 1);
        size_t w = 0;
        for (size_t i = 0; i < list->len; i++) {
                int m = sh_match_extglob(body, qmask, list->v[i]);
                int keep = neg ? m : !m;
                if (keep) {
                        list->v[w++] = list->v[i];
                } else {
                        free(list->v[i]);
                }
        }
        free(qmask);
        free(pat);
        list->len = w;
        if (list->v)
                list->v[w] = NULL;
        return 1;
}

static void comp_apply_prefix_suffix(strvec* nonnull list, const char* nullable prefix,
                                     const char* nullable suffix)
{
        const char* nonnull p = prefix ? prefix : "";
        const char* nonnull s = suffix ? suffix : "";
        if (!*p && !*s)
                return;
        for (size_t i = 0; i < list->len; i++) {
                size_t need = strlen(p) + strlen(list->v[i]) + strlen(s) + 1;
                char* nonnull n = xmalloc(need);
                snprintf(n, need, "%s%s%s", p, list->v[i], s);
                free(list->v[i]);
                list->v[i] = n;
        }
}

/* Generate candidates for CS against WORD. Returns number of matches.
 * *foundp receives nonzero when a compspec was applicable. */
static int gen_compspec_completions(comp_ctx* nonnull cc, const compspec* nonnull cs,
                                    const char* nonnull word, strvec* nonnull out,
                                    unsigned long* nullable effective_options)
{
        shell* nonnull sh = cc->sh;
        char* nonnull dq = comp_dequote(word);
        compspec* nonnull work = xcalloc(1, sizeof(*work));
        compspec_copy_into(work, cs);
        compspec* nullable oldcs = pcomp_curcs;
        char* nullable oldcmd = pcomp_curcmd;
        if (!cc->is_compgen) {
                pcomp_curcs = work;
                const char* nonnull cn = cc->compspec_name
                                             ? cc->compspec_name
                                             : (cc->cmdname[0] ? cc->cmdname : "");
                pcomp_curcmd = xstrdup(cn);
                comp_running++;
        }
        gen_actions(cc, work->actions, dq, out);
        if (work->globpat)
                gen_globpat_matches(work, out);
        if (work->words)
                gen_wordlist_matches(sh, work, dq, out);
        if (work->funcname)
                gen_function_matches(cc, work, word, out);
        if (work->command)
                gen_command_matches(cc, work, word, out);
        if (work->filterpat)
                (void)comp_filter_matches(out, work->filterpat, dq);
        if (work->prefix || work->suffix)
                comp_apply_prefix_suffix(out, work->prefix, work->suffix);
        if (work->options & COPT_DIRNAMES) {
                if (out->len == 0) {
                        cc->filename_desired = 1;
                        collect_file_candidates(dq, 1, out);
                }
        } else if (work->options & COPT_PLUSDIRS) {
                cc->filename_desired = 1;
                collect_file_candidates(dq, 1, out);
        }
        if (effective_options)
                *effective_options = work->options;
        if (!cc->is_compgen) {
                comp_running--;
                pcomp_curcs = oldcs;
                free(pcomp_curcmd);
                pcomp_curcmd = oldcmd;
        }
        compspec_free(work);
        free(work);
        free(dq);
        return (int)out->len;
}

/* ================= parsing/printing/builtins ================= */

static void parsed_comp_free(parsed_comp* nonnull p)
{
        free(p->globpat);
        free(p->words);
        free(p->prefix);
        free(p->suffix);
        free(p->funcname);
        free(p->command);
        free(p->filterpat);
        free(p->varname);
        p->globpat = p->words = p->prefix = p->suffix = NULL;
        p->funcname = p->command = p->filterpat = p->varname = NULL;
}

static void comp_usage(const char* nonnull tool)
{
        if (!strcmp(tool, "complete"))
                fprintf(stderr,
                        "complete: usage: complete [-abcdefgjksuv] [-pr] [-DEI] [-o option] "
                        "[-A action] [-G globpat] [-W wordlist] [-F function] [-C command] "
                        "[-X filterpat] [-P prefix] [-S suffix] [name ...]\n");
        else if (!strcmp(tool, "compgen"))
                fprintf(stderr,
                        "compgen: usage: compgen [-V varname] [-abcdefgjksuv] [-o option] "
                        "[-A action] [-G globpat] [-W wordlist] [-F function] [-C command] "
                        "[-X filterpat] [-P prefix] [-S suffix] [word]\n");
        else
                fprintf(stderr, "compopt: usage: compopt [-o|+o option] [-DEI] [name ...]\n");
}

static int parse_comp_action_opts(const char* nonnull tool, int argc,
                                  char* nullable* nonnull argv, parsed_comp* nonnull p,
                                  int allow_v)
{
        memset(p, 0, sizeof(*p));
        p->argi = 1;
        for (; p->argi < argc; p->argi++) {
                char* nonnull a = argv[p->argi];
                if (!strcmp(a, "--")) {
                        p->argi++;
                        break;
                }
                if (a[0] != '-' || !a[1])
                        break;
                for (size_t k = 1; a[k]; k++) {
                        char c = a[k];
                        const char* nullable arg = NULL;
                        int takes = (c == 'o' || c == 'A' || c == 'G' || c == 'W' ||
                                     c == 'P' || c == 'S' || c == 'X' || c == 'F' ||
                                     c == 'C' || c == 'V');
                        if (takes) {
                                if (a[k + 1]) {
                                        arg = a + k + 1;
                                        k = strlen(a) - 1;
                                } else if (p->argi + 1 < argc) {
                                        arg = argv[++p->argi];
                                } else {
                                        warnx_("%s: -%c: option requires an argument", tool, c);
                                        comp_usage(tool);
                                        return -1;
                                }
                        }
                        p->opt_given = 1;
                        switch (c) {
                        case 'a':
                        case 'b':
                        case 'c':
                        case 'd':
                        case 'e':
                        case 'f':
                        case 'g':
                        case 'j':
                        case 'k':
                        case 's':
                        case 'u':
                        case 'v':
                                p->actions |= action_opt(c);
                                break;
                        case 'o': {
                                int oi = option_index(arg ? arg : "");
                                if (oi < 0) {
                                        warnx_("%s: %s: invalid option name", tool, arg ? arg : "");
                                        return -1;
                                }
                                p->options |= comp_options[oi].flag;
                                break;
                        }
                        case 'A': {
                                int ai = action_index(arg ? arg : "");
                                if (ai < 0) {
                                        warnx_("%s: %s: invalid action name", tool, arg ? arg : "");
                                        return -1;
                                }
                                p->actions |= comp_actions[ai].flag;
                                break;
                        }
                        case 'G':
                                free(p->globpat);
                                p->globpat = xstrdup(arg ? arg : "");
                                break;
                        case 'W':
                                free(p->words);
                                p->words = xstrdup(arg ? arg : "");
                                break;
                        case 'P':
                                free(p->prefix);
                                p->prefix = xstrdup(arg ? arg : "");
                                break;
                        case 'S':
                                free(p->suffix);
                                p->suffix = xstrdup(arg ? arg : "");
                                break;
                        case 'X':
                                free(p->filterpat);
                                p->filterpat = xstrdup(arg ? arg : "");
                                break;
                        case 'F': {
                                const char* nonnull fn = arg ? arg : "";
                                if (!*fn || strpbrk(fn, "()<>;&| \t\n$")) {
                                        warnx_("%s: `%s': not a valid identifier", tool, fn);
                                        return -1;
                                }
                                free(p->funcname);
                                p->funcname = xstrdup(fn);
                                break;
                        }
                        case 'C':
                                free(p->command);
                                p->command = xstrdup(arg ? arg : "");
                                break;
                        case 'V':
                                if (!allow_v) {
                                        warnx_("%s: -V: invalid option", tool);
                                        comp_usage(tool);
                                        return -1;
                                }
                                if (!sh_is_valid_name(arg ? arg : "")) {
                                        warnx_("%s: `%s': not a valid identifier", tool,
                                               arg ? arg : "");
                                        return -1;
                                }
                                free(p->varname);
                                p->varname = xstrdup(arg ? arg : "");
                                break;
                        case 'p':
                                if (allow_v) {
                                        warnx_("%s: -p: invalid option", tool);
                                        comp_usage(tool);
                                        return -1;
                                }
                                p->pflag = 1;
                                break;
                        case 'r':
                                if (allow_v) {
                                        warnx_("%s: -r: invalid option", tool);
                                        comp_usage(tool);
                                        return -1;
                                }
                                p->rflag = 1;
                                break;
                        case 'D':
                                if (allow_v) {
                                        warnx_("%s: -D: invalid option", tool);
                                        comp_usage(tool);
                                        return -1;
                                }
                                p->Dflag = 1;
                                break;
                        case 'E':
                                if (allow_v) {
                                        warnx_("%s: -E: invalid option", tool);
                                        comp_usage(tool);
                                        return -1;
                                }
                                p->Eflag = 1;
                                break;
                        case 'I':
                                if (allow_v) {
                                        warnx_("%s: -I: invalid option", tool);
                                        comp_usage(tool);
                                        return -1;
                                }
                                p->Iflag = 1;
                                break;
                        default:
                                warnx_("%s: -%c: invalid option", tool, c);
                                comp_usage(tool);
                                return -1;
                        }
                }
        }
        return 0;
}

static void print_comp_options(unsigned long copts, int full)
{
        for (int i = 0; comp_options[i].name; i++) {
                if (copts & comp_options[i].flag)
                        printf("-o %s ", comp_options[i].name);
                else if (full)
                        printf("+o %s ", comp_options[i].name);
        }
}

static void print_comp_actions(unsigned long acts)
{
        for (int i = 0; comp_actions[i].name; i++)
                if (comp_actions[i].opt && (acts & comp_actions[i].flag))
                        printf("-%c ", comp_actions[i].opt);
        for (int i = 0; comp_actions[i].name; i++)
                if (!comp_actions[i].opt && (acts & comp_actions[i].flag))
                        printf("-A %s ", comp_actions[i].name);
}

static void print_sq_arg(const char* nullable arg, const char* nonnull flag)
{
        if (!arg)
                return;
        printf("%s '", flag);
        for (const char* nonnull p = arg; *p; p++) {
                if (*p == '\'')
                        fputs("'\\''", stdout);
                else
                        putchar(*p);
        }
        printf("' ");
}

static void print_plain_arg(const char* nullable arg, const char* nonnull flag)
{
        if (arg)
                printf("%s %s ", flag, arg);
}

static void print_cmd_name(const char* nonnull cmd)
{
        if (!strcmp(cmd, DEFAULTCMD))
                printf("-D");
        else if (!strcmp(cmd, EMPTYCMD))
                printf("-E");
        else if (!strcmp(cmd, INITIALWORD))
                printf("-I");
        else if (!*cmd)
                printf("''");
        else
                printf("%s", cmd);
}

static void print_one_completion(const char* nonnull cmd, const compspec* nonnull cs)
{
        printf("complete ");
        print_comp_options(cs->options, 0);
        print_comp_actions(cs->actions);
        print_sq_arg(cs->globpat, "-G");
        print_sq_arg(cs->words, "-W");
        print_sq_arg(cs->prefix, "-P");
        print_sq_arg(cs->suffix, "-S");
        print_sq_arg(cs->filterpat, "-X");
        print_sq_arg(cs->command, "-C");
        print_plain_arg(cs->funcname, "-F");
        print_cmd_name(cmd);
        printf("\n");
}

static void print_compopt_line(const char* nonnull cmd, const compspec* nonnull cs)
{
        printf("compopt ");
        print_comp_options(cs->options, 1);
        print_cmd_name(cmd);
        printf("\n");
}

static void print_all_completions(void)
{
        for (comp_entry* nullable e = comp_table; e; e = e->next)
                print_one_completion(e->name, &e->cs);
}

static int print_cmd_completions(const char* nonnull tool, int argc, char* nullable* nonnull argv,
                                 int from)
{
        int ret = 0;
        for (int i = from; i < argc; i++) {
                comp_entry* nullable e = comp_find(argv[i]);
                if (!e) {
                        warnx_("%s: %s: no completion specification", tool, argv[i]);
                        ret = 1;
                } else {
                        print_one_completion(e->name, &e->cs);
                }
        }
        return ret;
}

static int remove_cmd_completions(const char* nonnull tool, int argc, char* nullable* nonnull argv,
                                  int from)
{
        int ret = 0;
        for (int i = from; i < argc; i++) {
                if (!comp_remove(argv[i])) {
                        warnx_("%s: %s: no completion specification", tool, argv[i]);
                        ret = 1;
                }
        }
        return ret;
}

static int comp_target_name(const parsed_comp* nonnull p, const char* nullable* nonnull out)
{
        if (p->Dflag) {
                *out = DEFAULTCMD;
                return 1;
        }
        if (p->Eflag) {
                *out = EMPTYCMD;
                return 1;
        }
        if (p->Iflag) {
                *out = INITIALWORD;
                return 1;
        }
        return 0;
}

static int parse_compopt(int argc, char* nullable* nonnull argv, unsigned long* nonnull on,
                         unsigned long* nonnull off, int* nonnull Dflag, int* nonnull Eflag,
                         int* nonnull Iflag, int* nonnull argi)
{
        *on = *off = 0;
        *Dflag = *Eflag = *Iflag = 0;
        *argi = 1;
        for (; *argi < argc; (*argi)++) {
                char* nonnull a = argv[*argi];
                if (!strcmp(a, "--")) {
                        (*argi)++;
                        break;
                }
                if ((a[0] != '-' && a[0] != '+') || !a[1])
                        break;
                int sign = a[0] == '-';
                for (size_t k = 1; a[k]; k++) {
                        char c = a[k];
                        const char* nullable arg = NULL;
                        if (c == 'o') {
                                if (a[k + 1]) {
                                        arg = a + k + 1;
                                        k = strlen(a) - 1;
                                } else if (*argi + 1 < argc) {
                                        arg = argv[++*argi];
                                } else {
                                        warnx_("compopt: -o: option requires an argument");
                                        comp_usage("compopt");
                                        return -1;
                                }
                                int oi = option_index(arg ? arg : "");
                                if (oi < 0) {
                                        warnx_("compopt: %s: invalid option name", arg ? arg : "");
                                        return -1;
                                }
                                if (sign)
                                        *on |= comp_options[oi].flag;
                                else
                                        *off |= comp_options[oi].flag;
                                continue;
                        }
                        if (!sign) {
                                warnx_("compopt: +%c: invalid option", c);
                                comp_usage("compopt");
                                return -1;
                        }
                        switch (c) {
                        case 'D':
                                *Dflag = 1;
                                break;
                        case 'E':
                                *Eflag = 1;
                                break;
                        case 'I':
                                *Iflag = 1;
                                break;
                        default:
                                warnx_("compopt: -%c: invalid option", c);
                                comp_usage("compopt");
                                return -1;
                        }
                }
        }
        return 0;
}

int evil_complete_command(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        (void)sh;
        if (argc == 1) {
                print_all_completions();
                return 0;
        }
        parsed_comp p;
        if (parse_comp_action_opts("complete", argc, argv, &p, 0) < 0) {
                parsed_comp_free(&p);
                return 2;
        }
        const char* nullable target = NULL;
        int has_target = comp_target_name(&p, &target);
        int rest = p.argi;
        int has_names = rest < argc;
        if (p.pflag || (!p.opt_given && !has_names)) {
                int r = 0;
                if (has_target && target) {
                        comp_entry* nullable e = comp_find(target);
                        if (!e) {
                                warnx_("complete: %s: no completion specification", target);
                                r = 1;
                        } else {
                                print_one_completion(e->name, &e->cs);
                        }
                } else if (has_names) {
                        r = print_cmd_completions("complete", argc, argv, rest);
                } else {
                        print_all_completions();
                }
                parsed_comp_free(&p);
                return r;
        }
        if (p.rflag) {
                int r;
                if (has_target && target) {
                        if (!comp_remove(target)) {
                                warnx_("complete: %s: no completion specification", target);
                                r = 1;
                        } else {
                                r = 0;
                        }
                } else if (has_names) {
                        r = remove_cmd_completions("complete", argc, argv, rest);
                } else {
                        comp_flush();
                        r = 0;
                }
                parsed_comp_free(&p);
                return r;
        }
        if (!has_target && !has_names) {
                comp_usage("complete");
                parsed_comp_free(&p);
                return 2;
        }
        compspec cs = {0};
        cs.actions = p.actions;
        cs.options = p.options;
        cs.globpat = p.globpat ? xstrdup(p.globpat) : NULL;
        cs.words = p.words ? xstrdup(p.words) : NULL;
        cs.prefix = p.prefix ? xstrdup(p.prefix) : NULL;
        cs.suffix = p.suffix ? xstrdup(p.suffix) : NULL;
        cs.funcname = p.funcname ? xstrdup(p.funcname) : NULL;
        cs.command = p.command ? xstrdup(p.command) : NULL;
        cs.filterpat = p.filterpat ? xstrdup(p.filterpat) : NULL;
        int ret = 0;
        if (has_target && target) {
                if (!comp_insert(target, &cs))
                        ret = 1;
        } else {
                for (int i = rest; i < argc; i++)
                        if (!comp_insert(argv[i], &cs))
                                ret = 1;
        }
        compspec_free(&cs);
        parsed_comp_free(&p);
        return ret;
}

int evil_compgen_command(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        if (argc == 1)
                return 0;
        parsed_comp p;
        if (parse_comp_action_opts("compgen", argc, argv, &p, 1) < 0) {
                parsed_comp_free(&p);
                return 2;
        }
        if (!p.opt_given) {
                parsed_comp_free(&p);
                return 0;
        }
        const char* nonnull word = p.argi < argc ? argv[p.argi] : "";
        if (p.funcname)
                warnx_("compgen: warning: -F option may not work as you expect");
        if (p.command)
                warnx_("compgen: warning: -C option may not work as you expect");
        compspec cs = {0};
        cs.actions = p.actions;
        cs.options = p.options;
        cs.globpat = p.globpat ? xstrdup(p.globpat) : NULL;
        cs.words = p.words ? xstrdup(p.words) : NULL;
        cs.prefix = p.prefix ? xstrdup(p.prefix) : NULL;
        cs.suffix = p.suffix ? xstrdup(p.suffix) : NULL;
        cs.funcname = p.funcname ? xstrdup(p.funcname) : NULL;
        cs.command = p.command ? xstrdup(p.command) : NULL;
        cs.filterpat = p.filterpat ? xstrdup(p.filterpat) : NULL;
        comp_ctx cc = {.sh = sh, .line = "", .point = 0, .cmdname = "compgen", .is_compgen = 1};
        strvec list;
        sv_init(&list);
        unsigned long effective_options = cs.options;
        (void)gen_compspec_completions(&cc, &cs, word, &list, &effective_options);
        cs.options = effective_options;
        /* default file completion for COPT_DEFAULT / COPT_BASHDEFAULT */
        if (list.len == 0 && (cs.options & COPT_BASHDEFAULT)) {
                char* nonnull dq = comp_dequote(word);
                collect_file_candidates(dq, 0, &list);
                free(dq);
        }
        if (list.len == 0 && (cs.options & COPT_DEFAULT)) {
                char* nonnull dq = comp_dequote(word);
                collect_file_candidates(dq, 0, &list);
                free(dq);
        }
        int ret = list.len ? 0 : 1;
        if (p.varname && !sh_is_valid_name(p.varname)) {
                warnx_("compgen: `%s': not a valid identifier", p.varname);
                ret = 1;
        } else if (p.varname && sh_var_noassign(sh, p.varname)) {
                warnx_("compgen: %s: variable may not be assigned value", p.varname);
                ret = 1;
        } else if (p.varname) {
                var* nullable cur = var_find(sh->scope, p.varname);
                if (cur && (cur->attrs & V_READONLY)) {
                        warnx_("%s: readonly variable", p.varname);
                        ret = 1;
                } else {
                        var* nonnull v = var_set(sh->scope, p.varname);
                        if (v->attrs & V_ASSOC)
                                var_assoc_clear(v);
                        if (v->attrs & V_ARRAY)
                                var_array_clear(v);
                        free(v->value);
                        v->value = NULL;
                        v->attrs |= V_ARRAY;
                        v->attrs &= ~V_ASSOC;
                        for (size_t i = 0; i < list.len; i++)
                                var_array_set(v, i, list.v[i]);
                }
        } else {
                for (size_t i = 0; i < list.len; i++)
                        printf("%s\n", list.v[i]);
        }
        compspec_free(&cs);
        sv_free(&list);
        parsed_comp_free(&p);
        return ret;
}

int evil_compopt_command(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        (void)sh;
        unsigned long on, off;
        int Dflag, Eflag, Iflag, rest;
        if (parse_compopt(argc, argv, &on, &off, &Dflag, &Eflag, &Iflag, &rest) < 0)
                return 2;
        const char* nullable target = NULL;
        if (Dflag)
                target = DEFAULTCMD;
        else if (Eflag)
                target = EMPTYCMD;
        else if (Iflag)
                target = INITIALWORD;
        int ret = 0;
        if (!target && rest >= argc) {
                if (!comp_running || !pcomp_curcs) {
                        warnx_("compopt: not currently executing completion function");
                        return 1;
                }
                compspec* nonnull cs = pcomp_curcs;
                if (!on && !off) {
                        print_compopt_line(pcomp_curcmd ? pcomp_curcmd : "", cs);
                        return 0;
                }
                cs->options |= on;
                cs->options &= ~off;
                return 0;
        }
        if (target) {
                comp_entry* nullable e = comp_find(target);
                if (!e) {
                        warnx_("compopt: %s: no completion specification", target);
                        return 1;
                }
                if (!on && !off)
                        print_compopt_line(e->name, &e->cs);
                else {
                        e->cs.options |= on;
                        e->cs.options &= ~off;
                }
                return 0;
        }
        for (int i = rest; i < argc; i++) {
                comp_entry* nullable e = comp_find(argv[i]);
                if (!e) {
                        warnx_("compopt: %s: no completion specification", argv[i]);
                        ret = 1;
                        continue;
                }
                if (!on && !off)
                        print_compopt_line(e->name, &e->cs);
                else {
                        e->cs.options |= on;
                        e->cs.options &= ~off;
                }
        }
        return ret;
}

/* ================= readline glue ================= */

#if defined(HAVE_READLINE)

static match_gen match_state;
static strvec match_owner;

static char* nullable match_gen_next(const char* nonnull text, int state)
{
        (void)text;
        if (state == 0) {
                match_state.idx = 0;
                match_state.items = match_owner.v;
                match_state.n = match_owner.len;
        }
        if (match_state.idx >= match_state.n)
                return NULL;
        return xstrdup(match_state.items[match_state.idx++]);
}

static char** nullable matches_from_list(const char* nonnull text, const strvec* nonnull list)
{
        if (list->len == 0)
                return NULL;
        match_owner = *list;
        return rl_completion_matches(text, match_gen_next);
}

static char* nonnull evil_quote_filename(char* nonnull s, int rtype, char* nullable qcp)
{
        char qc = (qcp && *qcp) ? *qcp : 0;
        strbuf b;
        sb_init(&b);
        if (qc == '\'') {
                sb_putc(&b, '\'');
                for (const char* nonnull p = s; *p; p++) {
                        if (*p == '\'')
                                sb_puts(&b, "'\\''");
                        else
                                sb_putc(&b, *p);
                }
                if (rtype != MULT_MATCH)
                        sb_putc(&b, '\'');
                return sb_finish(&b);
        }
        if (qc == '"') {
                sb_putc(&b, '"');
                for (const char* nonnull p = s; *p; p++) {
                        if (*p == '\\' || *p == '"' || *p == '$' || *p == '`')
                                sb_putc(&b, '\\');
                        sb_putc(&b, *p);
                }
                if (rtype != MULT_MATCH)
                        sb_putc(&b, '"');
                return sb_finish(&b);
        }
        static const char* nonnull const special = " \t\n\\\"'@<>=;|&()#$`?*[!:{~";
        for (const char* nonnull p = s; *p; p++) {
                if (strchr(special, *p) || (rl_completer_word_break_characters &&
                                            strchr(rl_completer_word_break_characters, *p)))
                        sb_putc(&b, '\\');
                sb_putc(&b, *p);
        }
        return sb_finish(&b);
}

static char* nonnull evil_dequote_filename(char* nonnull text, int quote_char)
{
        strbuf b;
        sb_init(&b);
        int quoted = quote_char;
        for (const char* nonnull p = text; *p; p++) {
                if (quoted != '\'' && *p == '\\' && p[1]) {
                        if (quoted == '"' && !strchr("$`\"\\\n", p[1]))
                                sb_putc(&b, '\\');
                        sb_putc(&b, *++p);
                        continue;
                }
                if (quoted && *p == quoted) {
                        quoted = 0;
                        continue;
                }
                if (!quoted && (*p == '\'' || *p == '"')) {
                        quoted = *p;
                        continue;
                }
                sb_putc(&b, *p);
        }
        return sb_finish(&b);
}

static int evil_char_is_quoted(char* nonnull line, int ind)
{
        int quote = 0;
        for (int i = 0; i < ind && line[i]; i++) {
                char c = line[i];
                if (quote == '\'') {
                        if (c == '\'')
                                quote = 0;
                } else if (c == '\\') {
                        if (i + 1 == ind)
                                return 1;
                        i++;
                } else if (quote == '"') {
                        if (c == '"')
                                quote = 0;
                } else if (c == '\'' || c == '"') {
                        quote = c;
                }
        }
        return 0;
}

static void default_completion(shell* nonnull sh, const comp_ctx* nonnull cc,
                               const char* nonnull text, int start, int end,
                               strvec* nonnull out)
{
        (void)start;
        (void)end;
        if (text[0] == '$') {
                int first_char_loc = 1;
                int brace = text[first_char_loc] == '{';
                if (brace)
                        first_char_loc++;
                const char* nonnull prefix = text + first_char_loc;
                strvec vars;
                sv_init(&vars);
                collect_vars(sh, 0, prefix, &vars);
                for (size_t i = 0; i < vars.len; i++) {
                        size_t need = strlen(vars.v[i]) + first_char_loc + (brace ? 2 : 1);
                        char* nonnull m = xmalloc(need);
                        if (brace)
                                snprintf(m, need, "${%s}", vars.v[i]);
                        else
                                snprintf(m, need, "$%s", vars.v[i]);
                        sv_push(out, m);
                }
                sv_free(&vars);
                return;
        }
        if (cc->in_command_position) {
                if (!text[0] && shell_shopt_on(sh, "no_empty_cmd_completion"))
                        return;
                char* nonnull dq = comp_dequote(text);
                collect_commands(sh, dq, out);
                free(dq);
                return;
        }
        if (strpbrk(text, "*?[")) {
                glob_t g;
                memset(&g, 0, sizeof(g));
                strbuf pat;
                sb_init(&pat);
                sb_puts(&pat, text);
                sb_putc(&pat, '*');
                char* nonnull pattern = sb_finish(&pat);
                if (glob(pattern, 0, NULL, &g) == 0) {
                        for (size_t i = 0; i < g.gl_pathc; i++)
                                comp_push_copy(out, g.gl_pathv[i]);
                        globfree(&g);
                }
                free(pattern);
        }
}

static void apply_readline_options(unsigned long opts, int filename_desired)
{
        if (filename_desired || (opts & COPT_FILENAMES)) {
                rl_filename_completion_desired = 1;
                if (opts & COPT_FILENAMES) {
                        rl_filename_quoting_desired = 1;
                }
        }
        if (opts & COPT_FULLQUOTE)
                rl_full_quoting_desired = 1;
        if (opts & COPT_NOSPACE)
                rl_completion_suppress_append = 1;
        if (opts & COPT_NOQUOTE)
                rl_filename_quoting_desired = 0;
        if (opts & COPT_NOSORT)
                rl_sort_completion_matches = 0;
}

static char** nullable evil_attempt_completion(const char* nonnull text, int start, int end)
{
        shell* nullable sh = sh_current();
        if (!sh)
                return NULL;
        rl_attempted_completion_over = 0;
        rl_sort_completion_matches = 1;
        rl_filename_completion_desired = 0;
        rl_filename_quoting_desired = 1;
        rl_full_quoting_desired = 0;
        rl_completion_suppress_append = 0;
        const char* nonnull line = rl_line_buffer ? rl_line_buffer : "";
        cmd_context wctx;
        analyze_command_line(line, (size_t)rl_end, start, end, &wctx);
        comp_ctx cc = {.sh = sh,
                       .line = line,
                       .point = rl_point,
                       .cmdname = wctx.cmdname ? wctx.cmdname : "",
                       .in_command_position = wctx.in_command_position,
                       .comp_type = rl_completion_type,
                       .comp_key = rl_completion_invoking_key};
        int whitespace_only = comp_word_is_whitespace_only(line, start);
        compspec* nullable cs_copy = NULL;
        const char* nullable matched_name = NULL;
        int found = 0;
        if (shell_shopt_on(sh, "progcomp") && comp_table) {
                if (whitespace_only && !wctx.has_command) {
                        comp_entry* nullable e = comp_find(EMPTYCMD);
                        if (!e)
                                e = comp_find(DEFAULTCMD);
                        if (e) {
                                cs_copy = xcalloc(1, sizeof(*cs_copy));
                                compspec_copy_into(cs_copy, &e->cs);
                                matched_name = e->name;
                                found = 1;
                        }
                } else if (cc.in_command_position) {
                        comp_entry* nullable e = comp_find(INITIALWORD);
                        if (e) {
                                cs_copy = xcalloc(1, sizeof(*cs_copy));
                                compspec_copy_into(cs_copy, &e->cs);
                                matched_name = e->name;
                                found = 1;
                        }
                } else {
                        const char* nonnull cmd = cc.cmdname;
                        comp_entry* nullable e = comp_find(cmd);
                        if (!e) {
                                const char* nullable base = strrchr(cmd, '/');
                                if (base && base[1])
                                        e = comp_find(base + 1);
                        }
                        if (!e) {
                                const char* nullable alias = sh_alias_lookup(cmd);
                                if (alias && *alias) {
                                        strvec aw;
                                        sv_init(&aw);
                                        split_raw_words(alias, &aw);
                                        if (aw.len) {
                                                char* aname = comp_dequote(aw.v[0]);
                                                e = comp_find(aname);
                                                free(aname);
                                        }
                                        sv_free(&aw);
                                }
                        }
                        if (!e)
                                e = comp_find(DEFAULTCMD);
                        if (e) {
                                cs_copy = xcalloc(1, sizeof(*cs_copy));
                                compspec_copy_into(cs_copy, &e->cs);
                                matched_name = e->name;
                                found = 1;
                        }
                }
        }
        cc.compspec_name = matched_name ? xstrdup(matched_name) : NULL;
        strvec list;
        sv_init(&list);
        unsigned long found_options = 0;
        if (found && cs_copy) {
                found_options = cs_copy->options;
                (void)gen_compspec_completions(&cc, cs_copy, text, &list, &found_options);
                apply_readline_options(found_options, cc.filename_desired);
                rl_attempted_completion_over =
                    (found_options & COPT_DEFAULT) ? 0 : 1;
                if (list.len == 0 && (found_options & COPT_BASHDEFAULT))
                        default_completion(sh, &cc, text, start, end, &list);
        } else {
                default_completion(sh, &cc, text, start, end, &list);
                if (list.len == 0) {
                        /* fall back to readline's filename completion */
                        rl_attempted_completion_over = 0;
                }
        }
        char** nullable matches = NULL;
        if (list.len) {
                matches = matches_from_list(text, &list);
        } else if (cc.in_command_position) {
                rl_attempted_completion_over = 0;
        }
        if (!found && list.len == 0)
                rl_attempted_completion_over = 0;
        sv_free(&list);
        compspec_free(cs_copy);
        free(cs_copy);
        free(wctx.cmdname);
        free(cc.compspec_name);
        cc.compspec_name = NULL;
        (void)matched_name;
        return matches;
}
#endif

void evil_completion_init(void)
{
        if (comp_initialized)
                return;
        comp_initialized = 1;
#if defined(HAVE_READLINE)
        rl_attempted_completion_function = evil_attempt_completion;
        rl_completer_word_break_characters = " \t\n\"'@><=;|&(:";
        rl_completer_quote_characters = "'\"";
        rl_special_prefixes = "$@";
        rl_filename_quote_characters = " \t\n\\\"'@<>=;|&()#$`?*[!:{~";
        rl_filename_quoting_function = evil_quote_filename;
        rl_filename_dequoting_function = evil_dequote_filename;
        rl_char_is_quoted_p = evil_char_is_quoted;
#endif
}
