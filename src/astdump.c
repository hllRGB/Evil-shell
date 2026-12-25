// vim: set sw=8 ts=8 et:
/* Debug printer for the command AST (EVIL_DUMP_AST=1). Not a product
 * feature: the format is for humans and golden snapshots only. */
#include "common.h"
#if EVIL_ENABLE_DEBUG
#include "parser.h"

static void ind(FILE* nonnull o, int d)
{
        for (int i = 0; i < d; i++)
                fputs("  ", o);
}

static void dstr(FILE* nonnull o, const char* nullable s)
{
        fputc('"', o);
        for (; s && *s; s++) {
                unsigned char c = (unsigned char)*s;
                switch (c) {
                case '\n':
                        fputs("\\n", o);
                        break;
                case '\t':
                        fputs("\\t", o);
                        break;
                case '\r':
                        fputs("\\r", o);
                        break;
                case '\\':
                        fputs("\\\\", o);
                        break;
                case '"':
                        fputs("\\\"", o);
                        break;
                default:
                        if (c < 0x20 || c == 0x7f)
                                fprintf(o, "\\x%02x", c);
                        else
                                fputc(c, o);
                }
        }
        fputc('"', o);
}

static const char* nonnull redir_name(redir_type t)
{
        switch (t) {
        case REDIR_IN:
                return "<";
        case REDIR_OUT:
                return ">";
        case REDIR_APPEND:
                return ">>";
        case REDIR_RDWR:
                return "<>";
        case REDIR_DUP_IN:
                return "<&";
        case REDIR_DUP_OUT:
                return ">&";
        case REDIR_HEREDOC:
                return "<<";
        case REDIR_HERESTR:
                return "<<<";
        case REDIR_CLOBBER:
                return ">|";
        case REDIR_OUT_ERR:
                return "&>";
        case REDIR_APPEND_ERR:
                return "&>>";
        }
        return "?";
}

static void dump_word(FILE* nonnull o, const word* nonnull w)
{
        dstr(o, w->text);
        if (w->explicit_empty)
                fputs(" empty", o);
}

static void dump_redirs(FILE* nonnull o, const redirect* nullable r, int d)
{
        for (; r; r = r->next) {
                ind(o, d);
                fprintf(o, "(redir %s fd=%d", redir_name(r->type), r->fd);
                if (r->fd_var)
                        fprintf(o, " var=%s", r->fd_var);
                if (r->target) {
                        fputs(" target=", o);
                        dump_word(o, r->target);
                }
                if (r->hdoc_body) {
                        fputs(" body=", o);
                        dstr(o, r->hdoc_body);
                }
                if (r->hdoc_expand)
                        fputs(" expand", o);
                fputs(")\n", o);
        }
}

static void dump_words(FILE* nonnull o, const word_list* nullable wl, int d)
{
        for (; wl; wl = wl->next) {
                ind(o, d);
                fputs("(word ", o);
                dump_word(o, wl->w);
                fputs(")\n", o);
        }
}

static void dump_cmd(FILE* nonnull o, const command* nullable c, int d);

static void dump_body(FILE* nonnull o, const command* nullable c, int d)
{
        if (c)
                dump_cmd(o, c, d);
        else {
                ind(o, d);
                fputs("(empty)\n", o);
        }
}

static const char* nonnull conn_name(conn_type t)
{
        return t == CONN_AMP ? "&" : t == CONN_NEWLINE ? "newline"
                                                       : ";";
}

static void dump_cmd(FILE* nonnull o, const command* nullable c, int d)
{
        ind(o, d);
        if (!c) {
                fputs("(null)\n", o);
                return;
        }
        switch (c->type) {
        case CMD_SIMPLE:
                fputs("(simple\n", o);
                for (const elem* nullable e = c->u.simple.elems; e; e = e->next) {
                        if (e->type == ELEM_WORD) {
                                ind(o, d + 1);
                                fputs("(word ", o);
                                dump_word(o, e->u.w);
                                fputs(")\n", o);
                        } else {
                                ind(o, d + 1);
                                fprintf(o, "(array %s%s\n", e->u.arr.name,
                                        e->u.arr.append ? " +=" : " =");
                                for (const word_list* nullable wl = e->u.arr.values; wl; wl = wl->next) {
                                        ind(o, d + 2);
                                        dump_word(o, wl->w);
                                        fputc('\n', o);
                                }
                                ind(o, d + 1);
                                fputs(")\n", o);
                        }
                }
                dump_redirs(o, c->redirs, d + 1);
                ind(o, d);
                fputs(")\n", o);
                return;
        case CMD_PIPELINE:
                fprintf(o, "(pipeline @%d n=%d negate=%d\n", c->line,
                        c->u.pipeline.n, c->u.pipeline.negate);
                for (int i = 0; i < c->u.pipeline.n; i++) {
                        dump_cmd(o, c->u.pipeline.cmds[i], d + 1);
                        if (i + 1 < c->u.pipeline.n && c->u.pipeline.pipe_amp[i]) {
                                ind(o, d + 1);
                                fputs("(|&)\n", o);
                        }
                }
                break;
        case CMD_ANDOR:
                fprintf(o, "(andor n=%zu\n", c->u.andor.n);
                for (size_t i = 0; i < c->u.andor.n; i++) {
                        dump_cmd(o, c->u.andor.cmds[i], d + 1);
                        if (i + 1 < c->u.andor.n) {
                                ind(o, d + 1);
                                fputs(c->u.andor.ops[i] == ANDOR_AND ? "&&\n" : "||\n", o);
                        }
                }
                break;
        case CMD_LIST:
                fprintf(o, "(list n=%zu\n", c->u.list.n);
                for (size_t i = 0; i < c->u.list.n; i++) {
                        dump_cmd(o, c->u.list.cmds[i], d + 1);
                        if (c->u.list.conns[i] != CONN_SEMI || i + 1 == c->u.list.n) {
                                ind(o, d + 1);
                                fprintf(o, "%s\n", conn_name(c->u.list.conns[i]));
                        }
                }
                break;
        case CMD_SUBSHELL:
                fputs("(subshell\n", o);
                dump_body(o, c->u.group.sub, d + 1);
                break;
        case CMD_GROUP:
                fputs("(group\n", o);
                dump_body(o, c->u.group.sub, d + 1);
                break;
        case CMD_IF:
                fputs("(if\n", o);
                dump_body(o, c->u.if_cmd.cond, d + 1);
                dump_body(o, c->u.if_cmd.then_part, d + 1);
                if (c->u.if_cmd.else_part) {
                        ind(o, d + 1);
                        fputs("(else\n", o);
                        dump_body(o, c->u.if_cmd.else_part, d + 2);
                        ind(o, d + 1);
                        fputs(")\n", o);
                }
                break;
        case CMD_WHILE:
        case CMD_UNTIL:
                fprintf(o, "(%s\n", c->type == CMD_WHILE ? "while" : "until");
                dump_body(o, c->u.loop.cond, d + 1);
                dump_body(o, c->u.loop.body, d + 1);
                break;
        case CMD_FOR:
        case CMD_SELECT:
                if (c->u.for_cmd.arith) {
                        fprintf(o, "(%s-arith init=", c->type == CMD_FOR ? "for" : "select");
                        dstr(o, c->u.for_cmd.arith_init);
                        fputs(" cond=", o);
                        dstr(o, c->u.for_cmd.arith_cond);
                        fputs(" step=", o);
                        dstr(o, c->u.for_cmd.arith_step);
                        fputc('\n', o);
                } else {
                        fprintf(o, "(%s %s%s\n", c->type == CMD_FOR ? "for" : "select",
                                c->u.for_cmd.var, c->u.for_cmd.has_in ? " in" : "");
                        dump_words(o, c->u.for_cmd.words, d + 1);
                }
                dump_body(o, c->u.for_cmd.body, d + 1);
                break;
        case CMD_CASE:
                fputs("(case ", o);
                dump_word(o, c->u.case_cmd.word);
                fputc('\n', o);
                for (const case_clause* nullable cl = c->u.case_cmd.clauses; cl; cl = cl->next) {
                        ind(o, d + 1);
                        fprintf(o, "(clause term=%s\n",
                                cl->term == 1 ? ";&" : cl->term == 2 ? ";;&"
                                                                     : ";;");
                        dump_words(o, cl->patterns, d + 2);
                        dump_body(o, cl->body, d + 2);
                        ind(o, d + 1);
                        fputs(")\n", o);
                }
                break;
        case CMD_FUNCTION:
                fprintf(o, "(function %s\n", c->u.func.name);
                dump_body(o, c->u.func.body, d + 1);
                break;
        case CMD_ARITH:
                fprintf(o, "(arith @%d ", c->line);
                dstr(o, c->u.arith.text);
                fputc('\n', o);
                break;
        case CMD_COND:
                fputs("(cond ", o);
                dstr(o, c->u.cond.text);
                fputc('\n', o);
                break;
        case CMD_NEGATE:
                fputs("(negate\n", o);
                dump_body(o, c->u.negate.cmd, d + 1);
                break;
        case CMD_TIME:
                fprintf(o, "(time posix=%d\n", c->u.time_cmd.posix);
                dump_body(o, c->u.time_cmd.cmd, d + 1);
                break;
        case CMD_COPROC:
                fprintf(o, "(coproc %s\n", c->u.coproc.name);
                dump_body(o, c->u.coproc.body, d + 1);
                break;
        }
        dump_redirs(o, c->redirs, d + 1);
        ind(o, d);
        fputs(")\n", o);
}

void ast_dump(const command* nullable c, FILE* nonnull out)
{
        dump_cmd(out, c, 0);
}
#endif /* EVIL_ENABLE_DEBUG */
