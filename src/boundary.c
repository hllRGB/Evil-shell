// vim: set sw=8 ts=8 et:
/* Quote-aware scanning primitives shared by the lexer, the parser and
 * expansion (moved out of util.c). */
#include "util.h"

/* ---- quote-aware scanning ---- */

static const char* nonnull to_end(const char* nonnull p, const char* nullable end)
{
        return end ? end : p + strlen(p);
}

const char* nonnull scan_skip_sq(const char* nonnull p, const char* nullable end)
{
        end = to_end(p, end);
        p++; /* opening ' */
        while (p < end && *p != '\'')
                p++;
        return p < end ? p + 1 : end;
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

const char* nonnull scan_skip_group(const char* nonnull p, const char* nullable end, int open, int close);

const char* nonnull scan_skip_dq(const char* nonnull p, const char* nullable end)
{
        end = to_end(p, end);
        p++;
        while (p < end) {
                char c = *p;
                if (c == '\\')
                        p += (p + 1 < end) ? 2 : 1;
                else if (c == '"')
                        return p + 1;
                else if (c == '`')
                        p = scan_skip_bt(p, end);
                else if (c == '$' && p + 1 < end && p[1] == '(')
                        p = scan_skip_group(p + 2, end, '(', ')');
                else if (c == '$' && p + 1 < end && p[1] == '{')
                        p = scan_skip_group(p + 2, end, '{', '}');
                else
                        p++;
        }
        return end;
}

const char* nonnull scan_skip_dollar(const char* nonnull p, const char* nullable end)
{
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

const char* nullable scan_dparen_end(const char* nonnull p, const char* nonnull end)
{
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
                                p++;
                                continue;
                        }
                        depth--;
                        p++;
                        continue;
                }
                p++;
        }
        return NULL;
}
