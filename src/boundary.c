// vim: set sw=8 ts=8 et:
/* Quote-aware scanning primitives shared by the lexer, the parser and
 * expansion (moved out of util.c). */
#include "util.h"

/* ---- quote-aware scanning ---- */

const char* nonnull scan_skip_group(const char* nonnull p, const char* nullable end, int open, int close);

const char* nonnull scan_skip_dq_ex(const char* nonnull p, const char* nullable end, int* nullable err);

/* DOLBRACE states, shared with the quote-removal logic in parser.c
 * (bash parser.h): single quotes are only special in the pattern states. */
#define DB_PARAM 0x01

#define DB_OP 0x02

#define DB_WORD 0x04

#define DB_QUOTE 0x40

#define DB_QUOTE2 0x80

static const char* nonnull to_end(const char* nonnull p, const char* nullable end)
{
        return end ? end : p + strlen(p);
}

static const char* nonnull ansi_c_end(const char* nonnull p, const char* nonnull end)
{
        p++;
        while (p < end) {
                if (*p == '\\') {
                        p += (p + 1 < end) ? 2 : 1;
                        continue;
                }
                if (*p == '\'')
                        return p + 1;
                p++;
        }
        return end;
}

static int db_is_op(char c)
{
        return strchr("#%^,~:-=?+/", c) != NULL;
}

const char* nonnull scan_skip_sq(const char* nonnull p, const char* nullable end)
{
        end = to_end(p, end);
        p++; /* opening ' */
        while (p < end && *p != '\'')
                p++;
        return p < end ? p + 1 : end;
}

const char* nonnull scan_skip_bt(const char* nonnull p, const char* nullable end)
{
        end = to_end(p, end);
        p++;
        while (p < end) {
                if (*p == '\\')
                        p += (p + 1 < end) ? 2 : 1;
                else if (*p == '`')
                        return p + 1;
                else
                        p++;
        }
        return end;
}

const char* nonnull scan_skip_dq(const char* nonnull p, const char* nullable end)
{
        return scan_skip_dq_ex(p, end, NULL);
}

const char* nonnull scan_skip_dollar(const char* nonnull p, const char* nullable end)
{
        end = to_end(p, end);
        if (p + 1 >= end)
                return p + 1;
        char n = p[1];
        if (n == '(')
                return scan_skip_group(p + 2, end, '(', ')');
        if (n == '{')
                return scan_skip_group(p + 2, end, '{', '}');
        if (n == '[')
                return scan_skip_group(p + 2, end, '[', ']');
        if (n == '\'')
                return ansi_c_end(p + 1, end);
        if (n == '"')
                return scan_skip_dq(p + 1, end);
        return p + 1;
}

const char* nonnull scan_skip_group(const char* nonnull p, const char* nullable end, int open, int close)
{
        return scan_skip_group_ex(p, end, open, close, open == '(');
}

const char* nonnull scan_skip_group_ex(const char* nonnull p, const char* nullable end, int open, int close,
                                       int comments)
{
        end = to_end(p, end);
        const char* nonnull begin = p;
        int depth = 1;
        while (p < end) {
                char c = *p;
                if (c == '\\') {
                        p += (p + 1 < end) ? 2 : 1;
                        continue;
                }
                if (comments && c == '#' &&
                    (p == begin || strchr(" \t\n;&|()", p[-1]))) {
                        /* comment inside a command substitution / process substitution */
                        while (p < end && *p != '\n')
                                p++;
                        continue;
                }
                if (c == '\'') {
                        p = scan_skip_sq(p, end);
                        continue;
                }
                if (c == '"') {
                        p = scan_skip_dq(p, end);
                        continue;
                }
                if (c == '`') {
                        p = scan_skip_bt(p, end);
                        continue;
                }
                if (c == '$' && p + 1 < end && (p[1] == '(' || p[1] == '{')) {
                        p = scan_skip_dollar(p, end);
                        continue;
                }
                if (c == open)
                        depth++;
                else if (c == close) {
                        depth--;
                        if (depth == 0)
                                return p + 1;
                }
                p++;
        }
        return end;
}

const char* nonnull scan_dolbrace(const char* nonnull p, const char* nullable end, int* nullable err)
{
        end = to_end(p, end);
        const char* nonnull start = p;
        int state = DB_PARAM;
        int pass = 0;
        while (p < end) {
                char c = *p;
                if (pass) {
                        pass = 0;
                        p++;
                        continue;
                }
                if (c == '\\') {
                        pass = 1;
                        p++;
                        continue;
                }
                if (c == '$' && p + 1 < end && p[1] == '{') {
                        int nerr = 0;
                        p = scan_dolbrace(p + 2, end, &nerr);
                        if (nerr)
                                goto bad;
                        if (state == DB_QUOTE || state == DB_QUOTE2 || state == DB_WORD)
                                state = DB_PARAM;
                        continue;
                }
                if (c == '}') {
                        if (err)
                                *err = 0;
                        return p + 1;
                }
                if (c == '`') {
                        const char* nonnull q = scan_skip_bt(p, end);
                        if (!(q > p + 1 && q[-1] == '`'))
                                goto bad;
                        p = q;
                        continue;
                }
                if (c == '$' && p + 1 < end && (p[1] == '(' || p[1] == '[')) {
                        p = scan_skip_group(p + 2, end, p[1], p[1] == '(' ? ')' : ']');
                        continue;
                }
                if ((c == '<' || c == '>') && p + 1 < end && p[1] == '(') {
                        p = scan_skip_group(p + 2, end, '(', ')');
                        continue;
                }
                if (c == '$' && p + 1 < end && p[1] == '\'') {
                        const char* nonnull q = ansi_c_end(p + 1, end);
                        if (!(q > p + 2 && q[-1] == '\''))
                                goto bad;
                        p = q;
                        continue;
                }
                if (c == '"') {
                        p = scan_skip_dq_ex(p, end, err);
                        if (err && *err)
                                return end;
                        continue;
                }
                if (c == '\'') {
                        const char* nonnull q = scan_skip_sq(p, end);
                        if (!(q > p + 1 && q[-1] == '\''))
                                goto bad;
                        p = q;
                        continue;
                }
                /* transitions from bash parse.y:parse_matched_pair() */
                if (state == DB_PARAM && p != start &&
                    (c == '%' || c == '#' || c == '^' || c == ','))
                        state = DB_QUOTE;
                else if (state == DB_PARAM && c == '/' && p != start)
                        state = DB_QUOTE2;
                else if (state == DB_PARAM && db_is_op(c))
                        state = DB_OP;
                else if (state == DB_OP && !db_is_op(c))
                        state = DB_WORD;
                p++;
        }
bad:
        if (err)
                *err = 1;
        return end;
}

const char* nonnull scan_skip_dq_ex(const char* nonnull p, const char* nullable end, int* nullable err)
{
        end = to_end(p, end);
        p++;
        while (p < end) {
                char c = *p;
                if (c == '\\')
                        p += (p + 1 < end) ? 2 : 1;
                else if (c == '"')
                        return p + 1;
                else if (c == '`') {
                        const char* nonnull q = scan_skip_bt(p, end);
                        if (!(q > p + 1 && q[-1] == '`')) {
                                if (err)
                                        *err = 1;
                                return end;
                        }
                        p = q;
                } else if (c == '$' && p + 1 < end && p[1] == '(')
                        p = scan_skip_group(p + 2, end, '(', ')');
                else if (c == '$' && p + 1 < end && p[1] == '{') {
                        int nerr = 0;
                        p = scan_dolbrace(p + 2, end, &nerr);
                        if (nerr) {
                                if (err)
                                        *err = 1;
                                return end;
                        }
                } else
                        p++;
        }
        if (err)
                *err = 1;
        return end;
}

const char* nullable scan_dparen_end(const char* nonnull p, const char* nonnull end,
                                     int* nullable incomplete)
{
        if (incomplete)
                *incomplete = 0;
        int depth = 0;
        while (p < end) {
                char c = *p;
                if (c == '\\' && p + 1 < end) {
                        p += 2;
                        continue;
                }
                if (c == '\'' || c == '"') {
                        p = (c == '\'') ? scan_skip_sq(p, end) : scan_skip_dq(p, end);
                        continue;
                }
                if (c == '[') {
                        /* array subscript: brackets balanced, but quotes and
                         * escapes inside it still hide a ']' */
                        int bd = 0;
                        while (p < end) {
                                char d = *p;
                                if (d == '\\' && p + 1 < end) {
                                        p += 2;
                                        continue;
                                }
                                if (d == '\'' || d == '"') {
                                        p = (d == '\'') ? scan_skip_sq(p, end) : scan_skip_dq(p, end);
                                        continue;
                                }
                                if (d == '[')
                                        bd++;
                                else if (d == ']') {
                                        bd--;
                                        if (bd == 0) {
                                                p++;
                                                break;
                                        }
                                }
                                p++;
                        }
                        continue;
                }
                if (c == '(') {
                        depth++;
                        p++;
                        continue;
                }
                if (c == ')') {
                        if (depth == 0) {
                                if (p + 1 < end && p[1] == ')')
                                        return p;
                                if (p + 1 >= end) {
                                        /* could be the first half of `))` */
                                        if (incomplete)
                                                *incomplete = 1;
                                        return NULL;
                                }
                                /* unmatched ')' at depth 0: not arithmetic */
                                return NULL;
                        }
                        depth--;
                        p++;
                        continue;
                }
                p++;
        }
        if (incomplete)
                *incomplete = 1;
        return NULL;
}
