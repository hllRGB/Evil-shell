// vim: set sw=8 ts=8 et:
#include "param.h"

#include "util.h"

void sh_param_parse(const char* nonnull s, size_t n, SH_PARAM_REF* nonnull r)
{
        memset(r, 0, sizeof(*r));
        size_t i = 0;
        if (i < n && s[i] == '!' && i + 1 < n) {
                r->indirect = 1;
                i++;
        }
        /* bash's `#` quirks: the character after a leading `#` decides
         * whether `#` is a length prefix or the `$#` parameter itself.
         * ${##} is the length of $#, ${##x} is $# with a `#` pattern,
         * ${#-} is the length of $-, ${#-x} is $# with a `-` default. */
        int hash_param = 0; /* name is `#`, s[1] starts the operator */
        int hash_len = 0;   /* 1: length of `#`; 2: length of s[1] */
        if (!r->indirect && i < n && s[i] == '#') {
                if (i + 1 == n) {
                        hash_param = 1; /* ${#}: $# */
                } else {
                        char c = s[i + 1];
                        if (c == '#') {
                                if (i + 2 == n)
                                        hash_len = 1; /* ${##} */
                                else
                                        hash_param = 1;
                        } else if (strchr("-?@", c)) {
                                if (i + 2 == n)
                                        hash_len = 2;
                                else
                                        hash_param = 1;
                        } else if (strchr("%:=+/", c)) {
                                hash_param = 1;
                                if (i + 2 == n)
                                        r->length = 1; /* ${#%} is an error */
                        } else {
                                r->length = 1;
                                i++;
                        }
                }
        } else if (i < n && s[i] == '#' && i + 1 < n && s[i + 1] != '}') {
                r->length = 1;
                i++;
        }
        if (hash_param) {
                r->name[0] = '#';
                r->name[1] = 0;
                r->op_start = i + 1;
                r->arg_start = n;
                return;
        }
        if (hash_len) {
                r->length = 1;
                r->name[0] = hash_len == 2 ? s[i + 1] : '#';
                r->name[1] = 0;
                r->op_start = n;
                r->arg_start = n;
                return;
        }
        size_t ns = i;
        if (i < n && (isalpha((unsigned char)s[i]) || s[i] == '_')) {
                while (i < n && (isalnum((unsigned char)s[i]) || s[i] == '_'))
                        i++;
        } else if (i < n && isdigit((unsigned char)s[i])) {
                while (i < n && isdigit((unsigned char)s[i]))
                        i++;
        } else if (i < n && strchr("@*#?-$!0", s[i])) {
                i++;
        } else if (i < n && s[i] == '#') {
                i++;
        }
        size_t nl = i - ns;
        if (nl >= sizeof(r->name)) {
                r->overflow = 1;
                nl = sizeof(r->name) - 1;
        }
        memcpy(r->name, s + ns, nl);
        r->name[nl] = 0;

        if (i < n && s[i] == '[') {
                size_t st = i + 1;
                size_t j = st;
                int depth = 0;
                while (j < n) {
                        if (s[j] == '\\' && j + 1 < n) {
                                j += 2;
                                continue;
                        }
                        if (s[j] == '\'' || s[j] == '"') {
                                const char* nonnull q = (s[j] == '\'') ? scan_skip_sq(s + j, s + n)
                                                                       : scan_skip_dq(s + j, s + n);
                                j = (size_t)(q - s);
                                continue;
                        }
                        if (s[j] == '[')
                                depth++;
                        else if (s[j] == ']') {
                                if (depth == 0)
                                        break;
                                depth--;
                        }
                        j++;
                }
                size_t sl = j - st;
                if (sl >= sizeof(r->sub)) {
                        r->overflow = 1;
                        sl = sizeof(r->sub) - 1;
                }
                memcpy(r->sub, s + st, sl);
                r->sub[sl] = 0;
                r->has_sub = 1;
                i = (j < n) ? j + 1 : j;
        }
        r->op_start = i;
        r->arg_start = n;
}

int sh_param_slice_colon(const char* nonnull s, size_t n, size_t from)
{
        int depth = 0;
        int ternary = 0;
        size_t i = from;
        while (i < n) {
                char c = s[i];
                if (c == '\\' && i + 1 < n) {
                        i += 2;
                        continue;
                }
                if (c == '\'' || c == '"') {
                        const char* nonnull q = (c == '\'') ? scan_skip_sq(s + i, s + n)
                                                            : scan_skip_dq(s + i, s + n);
                        i = (size_t)(q - s);
                        continue;
                }
                if (c == '$' && i + 1 < n) {
                        const char* nonnull q = scan_skip_dollar(s + i, s + n);
                        i = (size_t)(q - s);
                        continue;
                }
                if (c == '[') {
                        depth++;
                } else if (c == ']') {
                        depth--;
                } else if (c == '?' && depth == 0) {
                        ternary++;
                } else if (c == ':' && depth == 0) {
                        if (ternary > 0)
                                ternary--; /* the colon of a ?: pair */
                        else
                                return (int)i;
                }
                i++;
        }
        return -1;
}

size_t sh_param_op(const char* nonnull inner, size_t n, size_t op_start, char* nonnull op)
{
        size_t i = op_start;
        op[0] = op[1] = op[2] = 0;
        if (i >= n)
                return i;
        if (inner[i] == ':' && i + 1 < n && strchr("-=?+", inner[i + 1])) {
                op[0] = ':';
                op[1] = inner[i + 1];
                i += 2;
        } else if (inner[i] == ':') {
                op[0] = ':';
                i += 1;
        } else if (strchr("-=?+", inner[i])) {
                op[0] = inner[i];
                i += 1;
        } else if (inner[i] == '#' || inner[i] == '%' || inner[i] == '^' || inner[i] == ',') {
                /* ##/%%/#/% (long/short prefix/suffix removal) and ^^/,,/^/,
                 * (case modification): a doubled letter selects the long form
                 * (bash subst.c: parameter_brace_expand) */
                op[0] = inner[i];
                i += 1;
                if (i < n && inner[i] == op[0]) {
                        op[1] = op[0];
                        i += 1;
                }
        } else if (inner[i] == '/') {
                op[0] = '/';
                i += 1;
                if (i < n && inner[i] == '/') {
                        op[1] = '/';
                        i += 1;
                } else if (i < n && (inner[i] == '#' || inner[i] == '%')) {
                        op[1] = inner[i];
                        i += 1;
                }
        } else if (inner[i] == '@' && i + 1 < n) {
                op[0] = '@';
                op[1] = inner[i + 1];
                i += 2;
        }
        return i;
}
