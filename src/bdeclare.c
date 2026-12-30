// vim: set sw=8 ts=8 et:
#include "builtins.h"

#include "arith.h"
#include "exec.h"
#include "expand.h"
#include "parser.h"

static int decl_p_names(shell* nonnull sh, int argc, char* nullable* nonnull argv,
                        int export_mode, int readonly_mode);

static int attr_bit(char c)
{
        switch (c) {
        case 'a':
                return V_ARRAY;
        case 'A':
                return V_ASSOC;
        case 'i':
                return V_INTEGER;
        case 'l':
                return V_LOWER;
        case 'u':
                return V_UPPER;
        case 'n':
                return V_NAMEREF;
        case 'r':
                return V_READONLY;
        case 't':
                return V_TRACE;
        case 'x':
                return V_EXPORT;
        case 'c':
                return V_CAPCASE;
        default:
                return 0;
        }
}

static void attr_letters(int attrs, char* nonnull buf, size_t n)
{
        var_attr_letters(attrs, buf, n);
}

static int cmp_name(const void* nonnull a, const void* nonnull b)
{
        return strcmp(*(char* const*)a, *(char* const*)b);
}

static int cmp_var(const void* nonnull a, const void* nonnull b)
{
        return strcmp((*(var* const*)a)->name, (*(var* const*)b)->name);
}

static void print_quoted(const char* nonnull s)
{
        int ctrl = 0;
        for (const char* nonnull p = s; p && *p; p++)
                if ((unsigned char)*p < 0x20 || *p == 0x7f) {
                        ctrl = 1;
                        break;
                }
        if (ctrl) {
                /* bash uses $'...' when control characters are present */
                fputs("$'", stdout);
                for (const unsigned char* nonnull p = (const unsigned char*)s; *p; p++) {
                        switch (*p) {
                        case '\n':
                                fputs("\\n", stdout);
                                break;
                        case '\t':
                                fputs("\\t", stdout);
                                break;
                        case '\r':
                                fputs("\\r", stdout);
                                break;
                        case '\a':
                                fputs("\\a", stdout);
                                break;
                        case '\b':
                                fputs("\\b", stdout);
                                break;
                        case '\f':
                                fputs("\\f", stdout);
                                break;
                        case '\v':
                                fputs("\\v", stdout);
                                break;
                        case '\\':
                                fputs("\\\\", stdout);
                                break;
                        case '\'':
                                fputs("\\'", stdout);
                                break;
                        default:
                                if (*p < 0x20 || *p == 0x7f)
                                        printf("\\%03o", *p);
                                else
                                        putchar(*p);
                        }
                }
                putchar('\'');
                return;
        }
        putchar('"');
        for (; s && *s; s++) {
                if (*s == '"' || *s == '\\' || *s == '$' || *s == '`')
                        putchar('\\');
                putchar(*s);
        }
        putchar('"');
}

/* the =([...]=...) part of an array/assoc value, if any */
static void print_array_value(var* nonnull v)
{
        if ((v->attrs & V_ARRAY) && (var_array_count(v) || v->assigned)) {
                printf("=(");
                int first = 1;
                var_array_iter it;
                intmax_t ai;
                char* nonnull av;
                var_array_iter_init(&it, v);
                while (var_array_iter_next(&it, &ai, &av)) {
                        if (!first)
                                putchar(' ');
                        first = 0;
                        printf("[%jd]=", ai);
                        print_quoted(av);
                }
                printf(")");
        } else if ((v->attrs & V_ASSOC) && (v->assoc_len || v->assigned)) {
                printf("=(");
                for (size_t i = 0; i < v->assoc_len; i++) {
                        const char* nonnull key = v->assoc[i].key;
                        int plain = 1;
                        for (const char* nonnull p = key; *p; p++)
                                if (!isalnum((unsigned char)*p) && !strchr("_.-", *p)) {
                                        plain = 0;
                                        break;
                                }
                        putchar('[');
                        if (plain)
                                fputs(key, stdout);
                        else
                                print_quoted(key);
                        putchar(']');
                        putchar('=');
                        print_quoted(v->assoc[i].val);
                        putchar(' ');
                }
                printf(")");
        }
}

static void print_decl(var* nonnull v, int readonly_posix)
{
        if (readonly_posix) {
                if (v->attrs & V_ASSOC)
                        printf("readonly -A %s", v->name);
                else if (v->attrs & V_ARRAY)
                        printf("readonly -a %s", v->name);
                else
                        printf("readonly %s", v->name);
        } else {
                char letters[16];
                attr_letters(v->attrs, letters, sizeof(letters));
                printf("declare -%s%s %s", letters[0] ? "" : "-", letters, v->name);
        }
        if (v->attrs & (V_ARRAY | V_ASSOC)) {
                print_array_value(v);
        } else if (v->value) {
                putchar('=');
                print_quoted(v->value);
        }
        putchar('\n');
}

/* bash's sh_single_quote: quote only when needed */
static void print_sq(const char* nonnull s)
{
        int need = 0;
        for (const char* nonnull p = s; *p; p++)
                if (!(isalnum((unsigned char)*p) || strchr("_./:@%+=,-", *p))) {
                        need = 1;
                        break;
                }
        if (!need) {
                fputs(s, stdout);
                return;
        }
        putchar('\'');
        for (const char* nonnull p = s; *p; p++) {
                if (*p == '\'')
                        fputs("'\\''", stdout);
                else
                        putchar(*p);
        }
        putchar('\'');
}

/* bare `declare'/`set' style: name=value, arrays quoted, no-value omitted */
static void print_assign_line(var* nonnull v)
{
        if (v->attrs & (V_ARRAY | V_ASSOC)) {
                fputs(v->name, stdout);
                print_array_value(v);
                putchar('\n');
        } else if (v->value) {
                printf("%s=", v->name);
                print_sq(v->value);
                putchar('\n');
        }
}

static void convert_to_array(var* nonnull v)
{
        if (v->attrs & V_ARRAY)
                return;
        char* nullable old = v->value;
        v->value = NULL;
        if (v->attrs & V_ASSOC) {
                /* leave assoc data, just switch */
                v->attrs &= ~V_ASSOC;
        }
        v->attrs |= V_ARRAY;
        if (old) {
                var_array_set(v, 0, old);
                free(old);
        }
}

static void convert_to_assoc(var* nonnull v)
{
        if (v->attrs & V_ASSOC)
                return;
        if (v->value) {
                char* nullable old = v->value;
                v->value = NULL;
                v->attrs |= V_ASSOC;
                v->attrs &= ~V_ARRAY;
                var_assoc_set(v, "0", old);
                free(old);
                return;
        }
        v->attrs |= V_ASSOC;
        v->attrs &= ~V_ARRAY;
}

static int apply_attrs(shell* nonnull sh, var* nonnull v, int set_mask, int clear_mask)
{
        /* -l and -u are mutually exclusive */
        if (set_mask & V_LOWER)
                clear_mask |= V_UPPER;
        if (set_mask & V_UPPER)
                clear_mask |= V_LOWER;
        if (v->attrs & V_READONLY) {
                /* bash allows re-marking readonly/export, but not removing
                 * readonly nor changing how the value is stored */
                int allowed = V_EXPORT | V_READONLY;
                if ((clear_mask & V_READONLY) ||
                    ((set_mask | clear_mask) & ~allowed)) {
                        warnx_("%s: readonly variable", v->name);
                        return 1;
                }
        }
        if ((clear_mask & V_ARRAY) && (v->attrs & V_ARRAY)) {
                warnx_("%s: cannot destroy array variables in this way", v->name);
                return 1;
        }
        if ((clear_mask & V_ASSOC) && (v->attrs & V_ASSOC)) {
                warnx_("%s: cannot destroy array variables in this way", v->name);
                return 1;
        }
        if ((set_mask & V_ASSOC) && (v->attrs & V_ARRAY)) {
                warnx_("%s: cannot convert indexed to associative array", v->name);
                return 1;
        }
        if ((set_mask & V_ARRAY) && (v->attrs & V_ASSOC)) {
                warnx_("%s: cannot convert associative to indexed array", v->name);
                return 1;
        }
        if (set_mask & V_ARRAY)
                convert_to_array(v);
        if (set_mask & V_ASSOC)
                convert_to_assoc(v);
        v->attrs |= set_mask;
        v->attrs &= ~clear_mask;
        (void)sh;
        return 0;
}

static var* nullable declare_target(shell* nonnull sh, const char* nonnull name,
                                    var_scope * nullable * nonnull scope_out,
                                    int global, int create, int raw, int create_global)
{
        var_scope* nullable scope = NULL;
        if (!global && !create_global && sh->cf.func_depth > 0)
                scope = sh->function_scope;
        *scope_out = scope;
        var* nullable v;
        if (global) /* -g: ignore shadowing locals */
                v = raw ? var_find_raw(sh->globals, name) : var_find(sh->globals, name);
        else if (scope && create)
                v = raw ? var_find_local_raw(scope, name) : var_find_local(scope, name);
        else if (raw)
                v = var_find_raw(sh->scope, name);
        else
                v = var_find(sh->scope, name);
        if (!raw && create && !scope) {
                var* nullable rv = var_find_raw(sh->scope, name);
                if (rv && (rv->attrs & V_NAMEREF))
                        /* unresolved nameref: create its target and address that */
                        v = var_set(sh->scope, name);
        }
        if (!v && create) {
                if (scope)
                        v = var_create(scope, name);
                else
                        v = var_create(sh->globals, name);
        }
        return v;
}

static int assign_to_var(shell* nonnull sh, var* nonnull v, const char* nullable sub,
                         int append, const char* nonnull value)
{
        char* nonnull val = sh_convert_value(sh, v, value, &append);
        int st = 0;
        if (sub && !(v->attrs & V_ASSOC)) {
                int err = 0;
                char* nonnull subexp = expand_to_string(sh, sub);
                intmax_t idx = arith_eval(sh, subexp, &err);
                if (err)
                        sh_arith_error(sh, "%s: %s", subexp, arith_err_text(err));
                free(subexp);
                if (idx < 0)
                        idx += var_array_max(v) + 1;
                if (idx < 0) {
                        warnx_("%s[%s]: bad array subscript", v->name, sub);
                        st = 1;
                } else {
                        sh_element_set(sh, v, 1, NULL, idx, append, val);
                }
        } else {
                sh_element_set(sh, v, sub != NULL, sub, 0, append, val);
        }
        free(val);
        return st;
}

static int assign_decl_value(shell* nonnull sh, var* nonnull v, const char* nullable sub,
                             int append, const char* nonnull val, int force_compound)
{
        size_t vlen = strlen(val);
        if ((!sub || force_compound) && vlen >= 2 && val[0] == '(' && val[vlen - 1] == ')' &&
            (v->attrs & (V_ARRAY | V_ASSOC))) {
                arena local;
                arena* a = sh_scratch_arena(sh);
                int owned = 0;
                if (!a) {
                        arena_init(&local);
                        a = &local;
                        owned = 1;
                }
                int ok = 0;
                word_list* nullable values = parser_parse_array_rhs(
                    a, val, vlen, sh->shopts.extglob, &ok);
                int st = ok ? sh_apply_array_values(sh, v, values, append) : -1;
                if (owned)
                        arena_destroy(&local);
                if (ok)
                        return st;
        }
        return assign_to_var(sh, v, sub, append, val);
}

/* returns 1 if arg was a name=value assignment */
static int split_assign(const char* nonnull arg, char* nonnull* nonnull name_out,
                        char* nullable* nonnull sub_out, int* nonnull append_out,
                        const char* nonnull* nonnull val_out)
{
        const char* nonnull s = arg;
        if (!(isalpha((unsigned char)*s) || *s == '_'))
                return 0;
        while (isalnum((unsigned char)*s) || *s == '_')
                s++;
        const char* nonnull name_end = s;
        const char *nullable sub_s = NULL, *nullable sub_e = NULL;
        if (*s == '[') {
                int depth = 0;
                sub_s = s + 1;
                while (*s) {
                        if (*s == '[')
                                depth++;
                        else if (*s == ']') {
                                depth--;
                                if (depth == 0) {
                                        sub_e = s;
                                        s++;
                                        break;
                                }
                        }
                        s++;
                }
                if (!sub_e)
                        return 0;
                name_end = sub_s - 1;
        }
        int append = 0;
        if (*s == '+') {
                append = 1;
                s++;
        }
        if (*s != '=')
                return 0;
        *name_out = xstrndup(arg, (size_t)(name_end - arg));
        *sub_out = sub_s ? xstrndup(sub_s, (size_t)(sub_e - sub_s)) : NULL;
        *append_out = append;
        *val_out = s + 1;
        return 1;
}

static int valid_name(const char* nullable s)
{
        if (!s || !(*s == '_' || isalpha((unsigned char)*s)))
                return 0;
        for (s++; *s; s++)
                if (!(*s == '_' || isalnum((unsigned char)*s)))
                        return 0;
        return 1;
}

static int valid_ref_target(const char* nullable s)
{
        if (!s || !*s)
                return 0;
        if (!(isalpha((unsigned char)*s) || *s == '_'))
                return 0;
        while (isalnum((unsigned char)*s) || *s == '_')
                s++;
        if (*s == '[') {
                int depth = 0;
                int closed = 0;
                while (*s) {
                        if (*s == '[') {
                                depth++;
                        } else if (*s == ']') {
                                depth--;
                                if (!depth) {
                                        s++;
                                        closed = 1;
                                        break;
                                }
                        }
                        s++;
                }
                if (!closed)
                        return 0;
        }
        return *s == 0;
}

/* parsed options and state of one declaration builtin call */

static int decl_parse_opts(shell* nonnull sh, int argc, char* nullable* nonnull argv,
                           int local_mode, int export_mode, int readonly_mode,
                           decl_opts* nonnull o)
{
        memset(o, 0, sizeof(*o));
        o->argi = 1;
        if (local_mode && sh->cf.func_depth == 0) {
                warnx_("local: can only be used in a function");
                return 1;
        }

        for (; o->argi < argc; o->argi++) {
                char* nullable a = argv[o->argi];
                if ((export_mode || readonly_mode) && a[0] == '+')
                        break;
                if (a[0] != '-' && a[0] != '+')
                        break;
                if (!strcmp(a, "--")) {
                        o->argi++;
                        break;
                }
                if (local_mode && !strcmp(a, "-")) {
                        /* `local -': make shell options local to the function */
                        sh_save_options(sh);
                        continue;
                }
                int sign = a[0] == '-';
                for (char* nullable q = a + 1; *q; q++) {
                        char c = *q;
                        if (readonly_mode && !strchr("aAfnp", c)) {
                                warnx_("readonly: -%c: invalid option", c);
                                return 2;
                        }
                        if (export_mode && !strchr("aAfnp", c)) {
                                warnx_("export: -%c: invalid option", c);
                                return 2;
                        }
                        if (readonly_mode && c == 'n') {
                                o->undo_ro = 1; /* bash: undocumented 'undo readonly' */
                                continue;
                        }
                        if (local_mode && c == 'I') {
                                o->inherit = sign;
                                continue;
                        }
                        if (c == 'p') {
                                o->print_mode = sign;
                                continue;
                        }
                        if (c == 'f') {
                                o->func_mode = sign;
                                continue;
                        }
                        if (c == 'F') {
                                o->func_mode = sign;
                                o->func_name_only = sign;
                                continue;
                        }
                        if (c == 'g') {
                                o->global = sign;
                                continue;
                        }
                        if (export_mode && c == 'n') {
                                if (sign)
                                        o->clear_mask |= V_EXPORT;
                                else
                                        o->set_mask |= V_EXPORT;
                                continue;
                        }
                        int bit = attr_bit(c);
                        if (!bit) {
                                warnx_("declare: -%c: invalid option", c);
                                return 2;
                        }
                        if (sign)
                                o->set_mask |= bit;
                        else
                                o->clear_mask |= bit;
                }
        }
        if (export_mode && !(o->clear_mask & V_EXPORT))
                o->set_mask |= V_EXPORT;
        if (readonly_mode && !o->undo_ro)
                o->set_mask |= V_READONLY;

        if (local_mode && sh->shopts.localvar_inherit)
                o->inherit = 1;

        return 0;
}

static int decl_functions(shell* nonnull sh, int argc, char* nullable* nonnull argv,
                          decl_opts* nonnull o, int export_mode, int readonly_mode)
{
        int status = 0;

        if (o->argi >= argc) {
                /* bash lists functions sorted by name */
                strvec names;
                sv_init(&names);
                for (func_entry* nullable f = sh->cmds.functions; f; f = f->next) {
                        if (readonly_mode && !(f->attrs & V_READONLY))
                                continue;
                        if (export_mode && !(f->attrs & V_EXPORT))
                                continue;
                        sv_push(&names, xstrdup(f->name));
                }
                sh_qsort(names.v, names.len, sizeof(char*), cmp_name);
                for (size_t i = 0; i < names.len; i++) {
                        func_entry* nullable f = sh_find_function(sh, names.v[i]);
                        if (!o->func_name_only)
                                sh_print_func_def(f);
                        if (o->func_name_only || readonly_mode || export_mode)
                                printf("declare -f%s%s %s\n",
                                       (f->attrs & V_READONLY) ? "r" : "",
                                       (f->attrs & V_EXPORT) ? "x" : "",
                                       f->name);
                }
                sv_free(&names);
                return 0;
        }
        for (; o->argi < argc; o->argi++) {
                func_entry* nullable f = sh_find_function(sh, argv[o->argi]);
                if (!f) {
                        if (readonly_mode)
                                warnx_("readonly: %s: not a function", argv[o->argi]);
                        status = 1;
                        continue;
                }
                if (o->set_mask & V_READONLY)
                        f->attrs |= V_READONLY;
                if (o->set_mask & V_EXPORT)
                        f->attrs |= V_EXPORT;
                if (o->clear_mask & V_EXPORT)
                        f->attrs &= ~V_EXPORT;
                if (o->set_mask & V_TRACE)
                        f->attrs |= V_TRACE;
                if (o->clear_mask & V_TRACE)
                        f->attrs &= ~V_TRACE;
                if (readonly_mode || export_mode ||
                    ((o->set_mask | o->clear_mask) & V_TRACE))
                        continue; /* setting does not print */
                if (o->func_name_only) {
                        if (o->print_mode)
                                printf("declare -f %s\n", f->name);
                        else if (sh->shopts.extdebug)
                                printf("%s %d %s\n", f->name, f->line, f->source);
                        else
                                puts(f->name);
                } else {
                        sh_print_func_def(f);
                }
        }
        return status;
}

static int decl_list(shell* nonnull sh, decl_opts* nonnull o, int local_mode, int export_mode,
                     int readonly_mode)
{

        if (local_mode) {
                /* bash lists the current function's locals sorted by name */
                var_scope* nullable s = sh->function_scope;
                if (!s)
                        return 0;
                var* nullable* nullable list = NULL;
                size_t n = 0;
                for (size_t i = 0; i < s->nbuckets; i++)
                        for (var* nullable v = s->buckets[i]; v; v = v->next) {
                                list = xrealloc(list, (n + 1) * sizeof(*list));
                                list[n++] = v;
                        }
                if (n > 1)
                        sh_qsort(list, n, sizeof(*list), cmp_var);
                for (size_t k = 0; k < n; k++) {
                        sh_sync_special_var(sh, list[k]);
                        print_decl(list[k], 0);
                }
                free(list);
                return 0;
        }
        /* list all variables, sorted by name (bash) */
        strvec seen;
        sv_init(&seen);
        var* nonnull* nullable list = NULL;
        size_t n = 0, cap = 0;
        for (var_scope* nullable s = sh->scope; s; s = s->parent) {
                if (s->temporary)
                        continue;
                for (size_t i = 0; i < s->nbuckets; i++) {
                        for (var* nullable v = s->buckets[i]; v; v = v->next) {
                                int dup = 0;
                                for (size_t k = 0; k < seen.len; k++)
                                        if (!strcmp(seen.v[k], v->name)) {
                                                dup = 1;
                                                break;
                                        }
                                if (dup)
                                        continue;
                                sv_push(&seen, xstrdup(v->name));
                                if (n == cap) {
                                        cap = cap ? cap * 2 : 64;
                                        list = xrealloc(list, cap * sizeof(*list));
                                }
                                list[n++] = v;
                        }
                }
        }
        if (n > 1)
                sh_qsort(list, n, sizeof(*list), cmp_var);
        for (size_t k = 0; k < n; k++) {
                var* nonnull v = list[k];
                if (o->set_mask && (v->attrs & o->set_mask) != o->set_mask)
                        continue;
                if (o->print_mode || export_mode || readonly_mode || o->set_mask) {
                        if (export_mode && !(v->attrs & V_EXPORT))
                                continue;
                        if (readonly_mode && !(v->attrs & V_READONLY))
                                continue;
                        sh_sync_special_var(sh, v);
                        print_decl(v, readonly_mode && sh->opts.posix);
                } else {
                        sh_sync_special_var(sh, v);
                        print_assign_line(v);
                }
        }
        free(list);
        sv_free(&seen);
        return 0;
}

static void inherit_contents(var* nonnull v, var* nonnull from)
{
        if (v == from)
                return;
        var_clear(v);
        v->attrs = from->attrs;
        v->assigned = from->assigned;
        if (from->attrs & V_ASSOC) {
                for (size_t i = 0; i < from->assoc_len; i++)
                        var_assoc_set(v, from->assoc[i].key, from->assoc[i].val);
        } else if (from->attrs & V_ARRAY) {
                var_array_iter it;
                intmax_t idx;
                char* nonnull val;
                var_array_iter_init(&it, from);
                while (var_array_iter_next(&it, &idx, &val))
                        var_array_set(v, (size_t)idx, val);
        } else if (from->value) {
                v->value = xstrdup(from->value);
        }
        if (v->name[0] == 'L') {
                shell* nullable sh = sh_current();
                if (sh)
                        sh_locale_var_changed(sh, v->name);
        }
}

static int decl_names(shell* nonnull sh, int argc, char* nullable* nonnull argv,
                      decl_opts* nonnull o, int local_mode, int export_mode,
                      int readonly_mode)
{
        int status = 0;
        for (; o->argi < argc; o->argi++) {
                char* nullable arg = argv[o->argi];
                if (local_mode && o->print_mode) {
                        /* local -p NAME only prints existing locals */
                        const char* nullable eq = strchr(arg, '=');
                        char* nonnull nm = eq ? xstrndup(arg, (size_t)(eq - arg)) : xstrdup(arg);
                        var* nullable lv = var_find_local_raw(sh->function_scope, nm);
                        if (!lv) {
                                warnx_("local: %s: not found", arg);
                                status = 1;
                        } else {
                                sh_sync_special_var(sh, lv);
                                print_decl(lv, 0);
                        }
                        free(nm);
                        continue;
                }
                char *nullable name = NULL, *nullable sub = NULL;
                const char* nullable val = NULL;
                int append = 0;
                var_scope* nullable scope = NULL;
                var* nullable v;
                if (!o->print_mode && split_assign(arg, &name, &sub, &append, &val)) {
                        if (!valid_name(name)) {
                                warnx_("`%s': not a valid identifier", arg);
                                status = 1;
                                free(name);
                                free(sub);
                                continue;
                        }
                        if (sh_restricted_name(sh, name)) {
                                if (export_mode || readonly_mode)
                                        warnx_("%s: readonly variable", name);
                                else
                                        warnx_("%s: %s: readonly variable", argv[0], name);
                                status = 1;
                                free(name);
                                free(sub);
                                continue;
                        }
                        int noassign = sh_var_noassign(sh, name);
                        int localizing = local_mode ||
                                         (!export_mode && !readonly_mode &&
                                          sh->cf.func_depth > 0 && !o->global);
                        if (noassign) {
                                if (localizing) {
                                        warnx_("%s: %s: variable may not be assigned value",
                                               argv[0], name);
                                        status = 1;
                                        free(name);
                                        free(sub);
                                        continue;
                                }
                                if (!export_mode && !readonly_mode) {
                                        free(name);
                                        free(sub);
                                        continue;
                                }
                        }
                        if ((o->set_mask & V_NAMEREF) && val && !valid_ref_target(val)) {
                                warnx_("declare: `%s': invalid variable name for name reference", val);
                                status = 1;
                                free(name);
                                free(sub);
                                continue;
                        }
                        if ((o->set_mask & V_NAMEREF) && val && !strcmp(val, name)) {
                                warnx_("declare: %s: nameref variable self references not allowed", name);
                                status = 1;
                                free(name);
                                free(sub);
                                continue;
                        }
                        {
                                /* a readonly variable cannot be shadowed or assigned */
                                var* nullable ro = var_find(sh->scope, name);
                                if (ro && (ro->attrs & V_READONLY)) {
                                        warnx_("%s: readonly variable", name);
                                        status = 1;
                                        free(name);
                                        free(sub);
                                        continue;
                                }
                        }
                        if (local_mode && !(o->set_mask & V_NAMEREF)) {
                                /* bash: \`local ref=v' on an existing local nameref
                                 * creates a plain local, it does not write through */
                                var* nullable rv = var_find_local_raw(sh->function_scope, name);
                                if (rv && (rv->attrs & V_NAMEREF)) {
                                        rv->attrs &= ~V_NAMEREF;
                                        free(rv->value);
                                        rv->value = NULL;
                                }
                        }
                        var* nullable inherit_from = NULL;
                        if (o->inherit && val == NULL && sh->scope->parent)
                                inherit_from = var_find(sh->scope->parent, name);
                        v = declare_target(sh, name, &scope, o->global, 1,
                                           (o->set_mask & V_NAMEREF) != 0,
                                           export_mode || readonly_mode);
                        if (inherit_from && v && v != inherit_from)
                                inherit_contents(v, inherit_from);
                        /* the value is assigned before the variable becomes
                         * readonly, so `readonly -a a=(1)' works (bash) */
                        int ro_set = o->set_mask & V_READONLY;
                        int set_mask = o->set_mask & ~V_READONLY;
                        if (apply_attrs(sh, v, set_mask, o->clear_mask)) {
                                status = 1;
                                free(name);
                                free(sub);
                                continue;
                        }
                        if (!noassign &&
                            assign_decl_value(sh, v, sub, append, val,
                                              (o->set_mask & (V_ARRAY | V_ASSOC)) != 0))
                                status = 1;
                        if (ro_set)
                                apply_attrs(sh, v, V_READONLY, 0);
                        if (sh->opts.allexport && v)
                                v->attrs |= V_EXPORT;
                        free(name);
                        free(sub);
                        continue;
                }
                /* plain name, possibly with a subscript */
                char* nullable br = strchr(arg, '[');
                char* nullable rb = br ? strrchr(br, ']') : NULL;
                if (br && (!rb || rb[1])) {
                        warnx_("declare: `%s': not a valid identifier", arg);
                        status = 1;
                        continue;
                }
                char* nonnull base = br ? xstrndup(arg, (size_t)(br - arg)) : xstrdup(arg);
                if (!valid_name(base)) {
                        warnx_("`%s': not a valid identifier", arg);
                        status = 1;
                        free(base);
                        continue;
                }
                if (o->print_mode && br) {
                        warnx_("declare: %s: not found", arg);
                        status = 1;
                        free(base);
                        continue;
                }
                int export_clear_only = export_mode && (o->clear_mask & V_EXPORT) &&
                                        !(o->set_mask & V_EXPORT);
                if (sh_restricted_name(sh, base)) {
                        if (export_mode || readonly_mode)
                                warnx_("%s: readonly variable", base);
                        else
                                warnx_("%s: %s: readonly variable", argv[0], base);
                        status = 1;
                        free(base);
                        continue;
                }
                if (!o->print_mode && sh_var_noassign(sh, base) &&
                    (local_mode ||
                     (!export_mode && !readonly_mode && sh->cf.func_depth > 0 && !o->global))) {
                        warnx_("%s: %s: variable may not be assigned value", argv[0], base);
                        status = 1;
                        free(base);
                        continue;
                }
                var* nullable inherit_from = NULL;
                if (o->inherit && sh->scope->parent)
                        inherit_from = var_find(sh->scope->parent, base);
                /* bash's -p ignores -g: print the normally-visible variable */
                v = declare_target(sh, base, &scope, o->global && !o->print_mode,
                                   !o->print_mode && !export_clear_only,
                                   o->print_mode || ((o->set_mask | o->clear_mask) & V_NAMEREF),
                                   export_mode || readonly_mode);
                if (inherit_from && v && v != inherit_from)
                        inherit_contents(v, inherit_from);
                free(base);
                if (!v) {
                        if (export_clear_only)
                                continue;
                        if (o->print_mode)
                                warnx_("declare: %s: not found", arg);
                        status = 1;
                        continue;
                }
                /* bash ignores the other flags when -p has names */
                if (!o->print_mode && (o->set_mask & V_NAMEREF) && v->value) {
                        if (!valid_ref_target(v->value)) {
                                warnx_("declare: `%s': invalid variable name for name reference", v->value);
                                status = 1;
                                continue;
                        }
                        if (!strcmp(v->value, v->name)) {
                                warnx_("declare: %s: nameref variable self references not allowed", v->name);
                                status = 1;
                                continue;
                        }
                }
                if (!o->print_mode && br && !(v->attrs & (V_ARRAY | V_ASSOC)) &&
                    !v->value)
                        v->attrs |= V_ARRAY; /* declare a[5] creates an array */
                int sm = o->set_mask;
                if ((readonly_mode || export_mode) && !br)
                        sm &= ~(V_ARRAY | V_ASSOC); /* plain name: bash keeps only x/r */
                if (!o->print_mode && apply_attrs(sh, v, sm, o->clear_mask))
                        status = 1;
                if (!o->print_mode && sh->opts.allexport && v)
                        v->attrs |= V_EXPORT;
                if (o->print_mode) {
                        sh_sync_special_var(sh, v);
                        print_decl(v, readonly_mode && sh->opts.posix);
                }
        }
        return status;
}

static int declare_core(shell* nonnull sh, int argc, char* nullable* nonnull argv,
                        int local_mode, int export_mode, int readonly_mode)
{
        decl_opts o;
        int r = decl_parse_opts(sh, argc, argv, local_mode, export_mode, readonly_mode, &o);
        if (r)
                return r;
        if (o.func_mode)
                return decl_functions(sh, argc, argv, &o, export_mode, readonly_mode);
        if (o.argi >= argc)
                return decl_list(sh, &o, local_mode, export_mode, readonly_mode);
        return decl_names(sh, argc, argv, &o, local_mode, export_mode, readonly_mode);
}

/* readonly/export: bash ignores -p when names are given */
static int decl_p_names(shell* nonnull sh, int argc, char* nullable* nonnull argv,
                        int export_mode, int readonly_mode)
{
        int name_at = argc;
        for (int i = 1; i < argc; i++) {
                if (argv[i][0] != '-' || !argv[i][1]) {
                        name_at = i;
                        break;
                }
                if (!strcmp(argv[i], "--")) {
                        name_at = i + 1;
                        break;
                }
        }
        if (name_at >= argc)
                return declare_core(sh, argc, argv, 0, export_mode, readonly_mode);
        char* nullable* nonnull av = xmalloc((size_t)argc * sizeof(char*));
        char* nullable* nonnull owned = xcalloc((size_t)argc, sizeof(char*));
        int n = 0;
        av[n++] = argv[0];
        for (int i = 1; i < argc; i++) {
                if (i >= name_at || !strcmp(argv[i], "--")) {
                        av[n++] = argv[i];
                        continue;
                }
                strbuf b;
                sb_init(&b);
                sb_putc(&b, '-');
                for (const char* nullable q = argv[i] + 1; *q; q++)
                        if (*q != 'p')
                                sb_putc(&b, *q);
                if (b.s && b.len > 1) {
                        char* nonnull s = sb_finish(&b);
                        owned[n] = s;
                        av[n++] = s;
                } else {
                        sb_free(&b);
                }
        }
        int st = declare_core(sh, n, av, 0, export_mode, readonly_mode);
        for (int i = 0; i < n; i++)
                free(owned[i]);
        free(owned);
        free(av);
        return st;
}

static int unset_element(shell* nonnull sh, var* nonnull v, const char* nonnull sub)
{
        if (!(v->attrs & V_ASSOC) && (!strcmp(sub, "@") || !strcmp(sub, "*"))) {
                /* bash: unset a[@] empties the whole indexed array */
                var_array_clear(v);
        } else if (v->attrs & V_ASSOC) {
                char* nonnull subexp = expand_to_string(sh, sub);
                if (!*subexp) {
                        warnx_("%s[%s]: bad array subscript", v->name, sub);
                        free(subexp);
                        return 1;
                }
                var_assoc_remove(v, subexp);
                free(subexp);
        } else {
                int err = 0;
                char* nonnull subexp = expand_to_string(sh, sub);
                intmax_t idx = arith_eval(sh, subexp, &err);
                if (err)
                        sh_arith_error(sh, "%s: %s", subexp, arith_err_text(err));
                free(subexp);
                if (idx < 0)
                        idx += var_array_max(v) + 1;
                if (idx < 0) {
                        warnx_("%s[%s]: bad array subscript", v->name, sub);
                        return 1;
                }
                /* handles the dense prefix, the sparse tail and the
                 * recomputed max index */
                var_array_unset(v, idx);
        }
        return 0;
}

static void unset_entry(shell* nonnull sh, const char* nonnull name, int mode_n)
{
        for (var_scope* nullable s = sh->scope; s; s = s->parent) {
                var* nullable vv = var_find_local_raw(s, name);
                if (!vv)
                        continue;
                /* bash keeps the binding (as unset) for the current
                 * function's locals; for outer scopes it removes it unless
                 * localvar_unset is enabled */
                if (s->parent && !mode_n &&
                    (s == sh->function_scope || sh->shopts.localvar_unset)) {
                        var_clear(vv);
                        vv->attrs = 0;
                } else {
                        var_remove(s, name);
                }
                break;
        }
}

static int unset_one(shell* nonnull sh, const char* nonnull arg0, int mode_f, int mode_v, int mode_n)
{
        int status = 0;
        char* nonnull arg = xstrdup(arg0);
        char* nonnull name = arg;
        char* nullable sub = NULL;
        char* nullable br = strchr(name, '[');
        if (br && !mode_f) {
                if (mode_n) {
                        /* unset -n ignores subscripted names (bash) */
                        free(arg);
                        return 0;
                }
                char* nullable rb = strrchr(br, ']');
                if (!rb || rb[1]) {
                        free(arg);
                        return 0; /* malformed subscript: silent no-op */
                }
                *rb = 0;
                sub = br + 1;
                *br = 0;
        }
        if (!mode_f && (!strcmp(name, "BASH_SOURCE") || !strcmp(name, "BASH_LINENO") ||
                        !strcmp(name, "BASH_ARGC") || !strcmp(name, "BASH_ARGV"))) {
                warnx_("unset: %s: cannot unset", name);
                status = 1;
                goto done;
        }
        if (!mode_f && !sub && (!strcmp(name, "UID") || !strcmp(name, "EUID") || !strcmp(name, "PPID") || !strcmp(name, "BASH_VERSINFO") || !strcmp(name, "SHELLOPTS") || !strcmp(name, "BASHOPTS") || sh_restricted_name(sh, name))) {
                warnx_("%s: cannot unset: readonly variable", name);
                status = 1;
                goto done;
        }
        if (!mode_f && !mode_n && !sub && !strcmp(name, "FUNCNAME")) {
                /* bash: FUNCNAME is gone for good */
                sh->cf.funcname_disabled = 1;
                unset_entry(sh, name, 0);
                goto done;
        }
        /* unset of a nameref unsets the referenced variable (bash) */
        var* nullable raw = var_find_raw(sh->scope, name);
        if (!mode_f && !mode_n && raw && (raw->attrs & V_NAMEREF)) {
                char* nullable rsub = NULL;
                int circular = 0;
                var* nullable tv = var_resolve_ex(sh->scope, name, sub, &rsub, NULL, NULL, &circular);
                if (circular) {
                        warnx_("warning: %s: circular name reference", name);
                        unset_entry(sh, name, 0);
                } else if (tv && (tv->attrs & V_READONLY)) {
                        warnx_("%s: cannot unset: readonly variable", name);
                        status = 1;
                } else if (tv) {
                        if (rsub) {
                                if (!*rsub) {
                                        if (tv->attrs & V_ASSOC) {
                                                warnx_("%s[\"\"]: bad array subscript", name);
                                                status = 1;
                                        }
                                } else {
                                        status |= unset_element(sh, tv, rsub);
                                }
                        } else {
                                unset_entry(sh, tv->name, 0);
                        }
                }
                free(rsub);
                goto done;
        }

        var* nullable v = mode_n ? var_find_raw(sh->scope, name) : var_find(sh->scope, name);
        if (!mode_f && v) {
                if (mode_n && !(v->attrs & V_NAMEREF))
                        goto done; /* -n only acts on namerefs (bash) */
                if (v->attrs & V_READONLY) {
                        warnx_("%s: cannot unset: readonly variable", name);
                        status = 1;
                } else if (sub && !(v->attrs & (V_ARRAY | V_ASSOC))) {
                        /* scalar: [0] is the variable itself, anything
                         * else is an error (bash) */
                        if (!strcmp(sub, "0")) {
                                unset_entry(sh, name, 0);
                        } else {
                                warnx_("%s: not an array variable", name);
                                status = 1;
                        }
                } else if (sub) {
                        if (!*sub) {
                                if (v->attrs & V_ASSOC) {
                                        warnx_("%s[\"\"]: bad array subscript", name);
                                        status = 1;
                                }
                        } else {
                                status |= unset_element(sh, v, sub);
                        }
                } else {
                        unset_entry(sh, name, mode_n);
                }
        } else if (mode_f || (!mode_v && !mode_n)) {
                if (sh_unset_function(sh, name))
                        status = 1;
        }
done:
        free(arg);
        return status;
}

void sh_print_func_def(const func_entry* nonnull f)
{
        command* nonnull body_cmd = f->body->cmd;
        if (body_cmd->type == CMD_GROUP && !body_cmd->redirs &&
            body_cmd->u.group.sub && body_cmd->u.group.sub->type == CMD_SIMPLE) {
                printf("%s () \n{ \n", f->name);
                char* nonnull body = sh_command_to_text(body_cmd->u.group.sub);
                printf("    %s\n}\n", body);
                free(body);
                return;
        }
        printf("%s () \n", f->name);
        if (f->body_text) {
                /* canonical bash header + original body text */
                puts(f->body_text);
                return;
        }
        if (f->source_text) {
                /* original definition text, kept out of the parser arena */
                puts(f->source_text);
                return;
        }
        printf("{\n");
        char* nonnull body = sh_command_to_text(body_cmd);
        if (!body || strstr(body, "..."))
                printf("\t: # body not representable as text\n");
        else
                puts(body);
        free(body);
        printf("}\n");
}

int bi_declare(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        return declare_core(sh, argc, argv, 0, 0, 0);
}

int bi_typeset(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        return declare_core(sh, argc, argv, 0, 0, 0);
}

int bi_local(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        return declare_core(sh, argc, argv, 1, 0, 0);
}

int bi_export(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        return decl_p_names(sh, argc, argv, 1, 0);
}

int bi_readonly(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        return decl_p_names(sh, argc, argv, 0, 1);
}

int bi_unset(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int mode_f = 0, mode_v = 0, mode_n = 0;
        int argi = 1;
        for (; argi < argc; argi++) {
                if (argv[argi][0] != '-')
                        break;
                if (!strcmp(argv[argi], "--")) {
                        argi++;
                        break;
                }
                for (char* nullable q = argv[argi] + 1; *q; q++) {
                        if (*q == 'f')
                                mode_f = 1;
                        else if (*q == 'v')
                                mode_v = 1;
                        else if (*q == 'n')
                                mode_n = 1;
                        else {
                                warnx_("unset: -%c: invalid option", *q);
                                return 2;
                        }
                }
        }

        if (mode_f && mode_v) {
                warnx_("unset: cannot simultaneously unset a function and a variable");
                return 1;
        }

        int status = 0;
        for (; argi < argc; argi++)
                status |= unset_one(sh, argv[argi], mode_f, mode_v, mode_n);
        return status;
}
