// vim: set sw=8 ts=8 et:
#include "builtins.h"

#include "arith.h"
#include "exec.h"
#include "expand.h"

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

static void attr_letters(int attrs, char* buf, size_t n)
{
        size_t k = 0;
        /* bash's order: a A f i n r t x c l u */
        if (attrs & V_ASSOC)
                buf[k++] = 'A';
        else if (attrs & V_ARRAY)
                buf[k++] = 'a';
        if (attrs & V_INTEGER)
                buf[k++] = 'i';
        if (attrs & V_NAMEREF)
                buf[k++] = 'n';
        if (attrs & V_READONLY)
                buf[k++] = 'r';
        if (attrs & V_TRACE)
                buf[k++] = 't';
        if (attrs & V_EXPORT)
                buf[k++] = 'x';
        if (attrs & V_CAPCASE)
                buf[k++] = 'c';
        if (attrs & V_LOWER)
                buf[k++] = 'l';
        if (attrs & V_UPPER)
                buf[k++] = 'u';
        buf[k] = 0;
        (void)n;
}

static int cmp_name(const void* a, const void* b)
{
        return strcmp(*(char* const*)a, *(char* const*)b);
}

static int cmp_var(const void* a, const void* b)
{
        return strcmp((*(var* const*)a)->name, (*(var* const*)b)->name);
}

static void print_quoted(const char* s)
{
        int ctrl = 0;
        for (const char* p = s; p && *p; p++)
                if ((unsigned char)*p < 0x20 || *p == 0x7f) {
                        ctrl = 1;
                        break;
                }
        if (ctrl) {
                /* bash uses $'...' when control characters are present */
                fputs("$'", stdout);
                for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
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
static void print_array_value(var* v)
{
        if ((v->attrs & V_ARRAY) && (var_array_count(v) || v->assigned)) {
                printf("=(");
                int first = 1;
                var_array_iter it;
                intmax_t ai;
                char* av;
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
                        const char* key = v->assoc[i].key;
                        int plain = 1;
                        for (const char* p = key; *p; p++)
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

static void print_decl(var* v)
{
        char letters[16];
        attr_letters(v->attrs, letters, sizeof(letters));
        printf("declare -%s%s %s", letters[0] ? "" : "-", letters, v->name);
        if (v->attrs & (V_ARRAY | V_ASSOC)) {
                print_array_value(v);
        } else if (v->value) {
                putchar('=');
                print_quoted(v->value);
        }
        putchar('\n');
}

/* bash's sh_single_quote: quote only when needed */
static void print_sq(const char* s)
{
        int need = 0;
        for (const char* p = s; *p; p++)
                if (!(isalnum((unsigned char)*p) || strchr("_./:@%+=,-", *p))) {
                        need = 1;
                        break;
                }
        if (!need) {
                fputs(s, stdout);
                return;
        }
        putchar('\'');
        for (const char* p = s; *p; p++) {
                if (*p == '\'')
                        fputs("'\\''", stdout);
                else
                        putchar(*p);
        }
        putchar('\'');
}

/* bare `declare'/`set' style: name=value, arrays quoted, no-value omitted */
static void print_assign_line(var* v)
{
        if (v->attrs & (V_ARRAY | V_ASSOC)) {
                printf("%s", v->name);
                print_array_value(v);
                putchar('\n');
        } else if (v->value) {
                printf("%s=", v->name);
                print_sq(v->value);
                putchar('\n');
        }
}

static void convert_to_array(var* v)
{
        if (v->attrs & V_ARRAY)
                return;
        char* old = v->value;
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

static void convert_to_assoc(var* v)
{
        if (v->attrs & V_ASSOC)
                return;
        if (v->value) {
                char* old = v->value;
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

static int apply_attrs(shell* sh, var* v, int set_mask, int clear_mask)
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
        if ((set_mask & V_ASSOC) && (v->attrs & V_ARRAY) && var_array_count(v) > 0) {
                warnx_("%s: cannot convert indexed to associative array", v->name);
                return 1;
        }
        if ((set_mask & V_ARRAY) && (v->attrs & V_ASSOC) && v->assoc_len > 0) {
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

static var* declare_target(shell* sh, const char* name, var_scope** scope_out,
                           int global, int create, int raw, int create_global)
{
        var_scope* scope = NULL;
        if (!global && !create_global && sh->func_depth > 0)
                scope = sh->function_scope;
        *scope_out = scope;
        var* v;
        if (global) /* -g: ignore shadowing locals */
                v = raw ? var_find_raw(sh->globals, name) : var_find(sh->globals, name);
        else if (raw)
                v = var_find_raw(sh->scope, name);
        else
                v = scope ? var_find_local(scope, name) : var_find(sh->scope, name);
        if (!raw && create && v && (v->attrs & V_NAMEREF))
                /* unresolved nameref: create its target and address that */
                v = var_set(sh->scope, name);
        if (!v && create) {
                if (scope)
                        v = var_create(scope, name);
                else
                        v = var_create(sh->globals, name);
        }
        return v;
}

static int assign_to_var(shell* sh, var* v, const char* sub, int append, const char* value)
{
        char* val = xstrdup(value);
        if (v->attrs & V_INTEGER) {
                int err = 0;
                intmax_t iv;
                if (append && !sub && !(v->attrs & (V_ARRAY | V_ASSOC))) {
                        strbuf eb;
                        sb_init(&eb);
                        sb_printf(&eb, "%s + (%s)", v->value ? v->value : "0", val);
                        iv = arith_eval(sh, eb.s, &err);
                        sb_free(&eb);
                        append = 0;
                } else {
                        iv = arith_eval(sh, val, &err);
                }
                if (err) {
                        warnx_("%s: %s", val, err == 2 ? "division by 0" : "arithmetic syntax error");
                        free(val);
                        return 1;
                }
                char buf[32];
                snprintf(buf, sizeof(buf), "%jd", iv);
                free(val);
                val = xstrdup(buf);
        }
        if (v->attrs & V_UPPER) {
                for (char* p = val; *p; p++)
                        *p = (char)toupper((unsigned char)*p);
        } else if (v->attrs & V_LOWER) {
                for (char* p = val; *p; p++)
                        *p = (char)tolower((unsigned char)*p);
        }
        if ((v->attrs & V_CAPCASE) && val[0])
                val[0] = (char)toupper((unsigned char)val[0]);
        if (sub) {
                if (v->attrs & V_ASSOC) {
                        if (append) {
                                char* old = var_assoc_get(v, sub);
                                if (v->attrs & V_INTEGER) {
                                        strbuf eb;
                                        sb_init(&eb);
                                        sb_printf(&eb, "%s + (%s)", old ? old : "0", val);
                                        int err = 0;
                                        intmax_t iv = arith_eval(sh, eb.s, &err);
                                        sb_free(&eb);
                                        char nb[32];
                                        snprintf(nb, sizeof(nb), "%jd", iv);
                                        var_assoc_set(v, sub, nb);
                                } else {
                                        strbuf b;
                                        sb_init(&b);
                                        sb_puts(&b, old ? old : "");
                                        sb_puts(&b, val);
                                        char* nv = sb_finish(&b);
                                        var_assoc_set(v, sub, nv);
                                        free(nv);
                                }
                        } else {
                                var_assoc_set(v, sub, val);
                        }
                } else {
                        int err = 0;
                        char* subexp = expand_to_string(sh, sub);
                        intmax_t idx = arith_eval(sh, subexp, &err);
                        if (err)
                                sh_error(sh, 1, "bad array subscript: %s", subexp);
                        free(subexp);
                        if (idx < 0)
                                idx += var_array_max(v) + 1;
                        if (idx < 0)
                                sh_error(sh, 1, "%s: bad array subscript", v->name);
                        if (append) {
                                char* old = var_array_get(v, idx);
                                if (v->attrs & V_INTEGER) {
                                        strbuf eb;
                                        sb_init(&eb);
                                        sb_printf(&eb, "%s + (%s)", old ? old : "0", val);
                                        int err2 = 0;
                                        intmax_t iv = arith_eval(sh, eb.s, &err2);
                                        sb_free(&eb);
                                        char nb[32];
                                        snprintf(nb, sizeof(nb), "%jd", iv);
                                        var_array_set(v, (size_t)idx, nb);
                                } else {
                                        strbuf b;
                                        sb_init(&b);
                                        sb_puts(&b, old ? old : "");
                                        sb_puts(&b, val);
                                        char* nv = sb_finish(&b);
                                        var_array_set(v, (size_t)idx, nv);
                                        free(nv);
                                }
                        } else {
                                var_array_set(v, (size_t)idx, val);
                        }
                }
        } else if (v->attrs & V_ARRAY) {
                if (append)
                        var_array_set(v, (size_t)(var_array_max(v) + 1), val);
                else
                        var_array_set(v, 0, val);
        } else if (v->attrs & V_ASSOC) {
                if (append) {
                        char* old = var_assoc_get(v, "0");
                        strbuf b;
                        sb_init(&b);
                        sb_puts(&b, old ? old : "");
                        sb_puts(&b, val);
                        char* nv = sb_finish(&b);
                        var_assoc_set(v, "0", nv);
                        free(nv);
                } else {
                        var_assoc_set(v, "0", val);
                }
        } else if (append) {
                char* nv = xmalloc(strlen(v->value ? v->value : "") + strlen(val) + 1);
                strcpy(nv, v->value ? v->value : "");
                strcat(nv, val);
                free(v->value);
                v->value = nv;
        } else {
                free(v->value);
                v->value = xstrdup(val);
        }
        free(val);
        return 0;
}

/* returns 1 if arg was a name=value assignment */
static int split_assign(const char* arg, char** name_out, char** sub_out, int* append_out, const char** val_out)
{
        const char* s = arg;
        if (!(isalpha((unsigned char)*s) || *s == '_'))
                return 0;
        while (isalnum((unsigned char)*s) || *s == '_')
                s++;
        const char* name_end = s;
        const char *sub_s = NULL, *sub_e = NULL;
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

static int valid_name(const char* s)
{
        if (!s || !(*s == '_' || isalpha((unsigned char)*s)))
                return 0;
        for (s++; *s; s++)
                if (!(*s == '_' || isalnum((unsigned char)*s)))
                        return 0;
        return 1;
}

static int valid_ref_target(const char* s)
{
        if (!s || !*s)
                return 0;
        if (!(isalpha((unsigned char)*s) || *s == '_'))
                return 0;
        while (isalnum((unsigned char)*s) || *s == '_')
                s++;
        if (*s == '[') {
                int depth = 0;
                while (*s) {
                        if (*s == '[') {
                                depth++;
                        } else if (*s == ']') {
                                depth--;
                                if (!depth) {
                                        s++;
                                        break;
                                }
                        }
                        s++;
                }
        }
        return *s == 0;
}

void sh_print_func_def(func_entry* f)
{
        if (f->source_text) {
                /* original definition text, kept out of the parser arena */
                printf("%s\n", f->source_text);
                return;
        }
        printf("%s ()\n{\n", f->name);
        char* body = sh_command_to_text(f->body);
        if (!body || strstr(body, "..."))
                printf("\t: # body not representable as text\n");
        else
                printf("%s\n", body);
        free(body);
        printf("}\n");
}

static int declare_core(shell* sh, int argc, char** argv, int local_mode, int export_mode, int readonly_mode)
{
        int set_mask = 0, clear_mask = 0;
        int global = 0, print_mode = 0, func_mode = 0, func_name_only = 0;
        int undo_ro = 0;
        int inherit = 0; /* local -I: inherit the caller's value */
        int argi = 1;

        if (local_mode && sh->func_depth == 0) {
                warnx_("local: can only be used in a function");
                return 1;
        }

        for (; argi < argc; argi++) {
                char* a = argv[argi];
                if (a[0] != '-' && a[0] != '+')
                        break;
                if (!strcmp(a, "--")) {
                        argi++;
                        break;
                }
                if (local_mode && !strcmp(a, "-")) {
                        /* `local -': make shell options local to the function */
                        sh_save_options(sh);
                        continue;
                }
                int sign = a[0] == '-';
                for (char* q = a + 1; *q; q++) {
                        char c = *q;
                        if (readonly_mode && !strchr("aAfnp", c)) {
                                warnx_("readonly: -%c: invalid option", c);
                                return 2;
                        }
                        if (readonly_mode && c == 'n') {
                                undo_ro = 1; /* bash: undocumented 'undo readonly' */
                                continue;
                        }
                        if (local_mode && c == 'I') {
                                inherit = sign;
                                continue;
                        }
                        if (c == 'p') {
                                print_mode = sign;
                                continue;
                        }
                        if (c == 'f') {
                                func_mode = sign;
                                continue;
                        }
                        if (c == 'F') {
                                func_mode = sign;
                                func_name_only = sign;
                                continue;
                        }
                        if (c == 'g') {
                                global = sign;
                                continue;
                        }
                        if (export_mode && c == 'n') {
                                if (sign)
                                        clear_mask |= V_EXPORT;
                                else
                                        set_mask |= V_EXPORT;
                                continue;
                        }
                        int bit = attr_bit(c);
                        if (!bit) {
                                warnx_("declare: -%c: invalid option", c);
                                return 2;
                        }
                        if (sign)
                                set_mask |= bit;
                        else
                                clear_mask |= bit;
                }
        }
        if (export_mode)
                set_mask |= V_EXPORT;
        if (readonly_mode && !undo_ro)
                set_mask |= V_READONLY;

        if (local_mode && sh->shopt_localvar_inherit)
                inherit = 1;
        int status = 0;

        if (func_mode) {
                if (argi >= argc) {
                        /* bash lists functions sorted by name */
                        strvec names;
                        sv_init(&names);
                        for (func_entry* f = sh->functions; f; f = f->next) {
                                if (readonly_mode && !(f->attrs & V_READONLY))
                                        continue;
                                if (export_mode && !(f->attrs & V_EXPORT))
                                        continue;
                                sv_push(&names, xstrdup(f->name));
                        }
                        qsort(names.v, names.len, sizeof(char*), cmp_name);
                        for (size_t i = 0; i < names.len; i++) {
                                func_entry* f = sh_find_function(sh, names.v[i]);
                                if (!func_name_only)
                                        sh_print_func_def(f);
                                if (func_name_only || readonly_mode || export_mode)
                                        printf("declare -f%s%s %s\n",
                                               (f->attrs & V_READONLY) ? "r" : "",
                                               (f->attrs & V_EXPORT) ? "x" : "",
                                               f->name);
                        }
                        sv_free(&names);
                        return 0;
                }
                for (; argi < argc; argi++) {
                        func_entry* f = sh_find_function(sh, argv[argi]);
                        if (!f) {
                                if (readonly_mode)
                                        warnx_("readonly: %s: not a function", argv[argi]);
                                status = 1;
                                continue;
                        }
                        if (set_mask & V_READONLY)
                                f->attrs |= V_READONLY;
                        if (set_mask & V_EXPORT)
                                f->attrs |= V_EXPORT;
                        if (clear_mask & V_EXPORT)
                                f->attrs &= ~V_EXPORT;
                        if (readonly_mode || export_mode)
                                continue; /* setting does not print */
                        if (func_name_only) {
                                if (print_mode)
                                        printf("declare -f %s\n", f->name);
                                else if (sh->shopt_extdebug)
                                        printf("%s %d %s\n", f->name, f->line, f->source);
                                else
                                        printf("%s\n", f->name);
                        } else {
                                sh_print_func_def(f);
                        }
                }
                return status;
        }

        if (argi >= argc) {
                if (local_mode) {
                        /* bash lists the current function's locals */
                        var_scope* s = sh->function_scope;
                        if (s)
                                for (size_t i = 0; i < s->nbuckets; i++)
                                        for (var* v = s->buckets[i]; v; v = v->next)
                                                print_decl(v);
                        return 0;
                }
                /* list all variables, sorted by name (bash) */
                strvec seen;
                sv_init(&seen);
                var** list = NULL;
                size_t n = 0, cap = 0;
                for (var_scope* s = sh->scope; s; s = s->parent) {
                        for (size_t i = 0; i < s->nbuckets; i++) {
                                for (var* v = s->buckets[i]; v; v = v->next) {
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
                qsort(list, n, sizeof(*list), cmp_var);
                for (size_t k = 0; k < n; k++) {
                        var* v = list[k];
                        if (set_mask && (v->attrs & set_mask) != set_mask)
                                continue;
                        if (print_mode || export_mode || readonly_mode || set_mask) {
                                if (export_mode && !(v->attrs & V_EXPORT))
                                        continue;
                                if (readonly_mode && !(v->attrs & V_READONLY))
                                        continue;
                                print_decl(v);
                        } else {
                                print_assign_line(v);
                        }
                }
                free(list);
                sv_free(&seen);
                return 0;
        }

        for (; argi < argc; argi++) {
                char* arg = argv[argi];
                if (local_mode && print_mode) {
                        /* local -p NAME only prints existing locals */
                        const char* eq = strchr(arg, '=');
                        char* nm = eq ? xstrndup(arg, (size_t)(eq - arg)) : xstrdup(arg);
                        var* lv = var_find_local_raw(sh->function_scope, nm);
                        if (!lv) {
                                warnx_("local: %s: not found", arg);
                                status = 1;
                        } else {
                                print_decl(lv);
                        }
                        free(nm);
                        continue;
                }
                char *name = NULL, *sub = NULL;
                const char* val = NULL;
                int append = 0;
                var_scope* scope = NULL;
                var* v;
                if (!print_mode && split_assign(arg, &name, &sub, &append, &val)) {
                        if (!valid_name(name)) {
                                warnx_("`%s': not a valid identifier", arg);
                                status = 1;
                                free(name);
                                free(sub);
                                continue;
                        }
                        if ((set_mask & V_NAMEREF) && val && !valid_ref_target(val)) {
                                warnx_("declare: `%s': invalid variable name for name reference", val);
                                status = 1;
                                free(name);
                                free(sub);
                                continue;
                        }
                        if ((set_mask & V_NAMEREF) && val && !strcmp(val, name)) {
                                warnx_("declare: %s: nameref variable self references not allowed", name);
                                status = 1;
                                free(name);
                                free(sub);
                                continue;
                        }
                        {
                                /* a readonly variable cannot be shadowed or assigned */
                                var* ro = var_find(sh->scope, name);
                                if (ro && (ro->attrs & V_READONLY)) {
                                        warnx_("%s: readonly variable", name);
                                        status = 1;
                                        free(name);
                                        free(sub);
                                        continue;
                                }
                        }
                        if (local_mode && !(set_mask & V_NAMEREF)) {
                                /* bash: \`local ref=v' on an existing local nameref
                                 * creates a plain local, it does not write through */
                                var* rv = var_find_local_raw(sh->function_scope, name);
                                if (rv && (rv->attrs & V_NAMEREF)) {
                                        rv->attrs &= ~V_NAMEREF;
                                        free(rv->value);
                                        rv->value = NULL;
                                }
                        }
                        var* inherit_from = NULL;
                        if (inherit && val == NULL && sh->scope->parent)
                                inherit_from = var_find(sh->scope->parent, name);
                        v = declare_target(sh, name, &scope, global, 1,
                                           (set_mask & V_NAMEREF) != 0,
                                           export_mode || readonly_mode);
                        if (inherit_from && v && v != inherit_from) {
                                /* local -I: start from the caller's value */
                                free(v->value);
                                v->value = inherit_from->value
                                               ? xstrdup(inherit_from->value)
                                               : NULL;
                        }
                        /* the value is assigned before the variable becomes
                         * readonly, so `readonly -a a=(1)' works (bash) */
                        int ro_set = set_mask & V_READONLY;
                        set_mask &= ~V_READONLY;
                        if (apply_attrs(sh, v, set_mask, clear_mask)) {
                                status = 1;
                                free(name);
                                free(sub);
                                continue;
                        }
                        if (assign_to_var(sh, v, sub, append, val))
                                status = 1;
                        if (ro_set)
                                apply_attrs(sh, v, V_READONLY, 0);
                        free(name);
                        free(sub);
                        continue;
                }
                /* plain name, possibly with a subscript */
                char* br = strchr(arg, '[');
                char* rb = br ? strrchr(br, ']') : NULL;
                if (br && (!rb || rb[1])) {
                        warnx_("declare: `%s': not a valid identifier", arg);
                        status = 1;
                        continue;
                }
                char* base = br ? xstrndup(arg, (size_t)(br - arg)) : xstrdup(arg);
                if (!valid_name(base)) {
                        warnx_("`%s': not a valid identifier", arg);
                        status = 1;
                        free(base);
                        continue;
                }
                var* inherit_from = NULL;
                if (inherit && sh->scope->parent)
                        inherit_from = var_find(sh->scope->parent, base);
                /* bash's -p ignores -g: print the normally-visible variable */
                v = declare_target(sh, base, &scope, global && !print_mode, !print_mode,
                                   print_mode || ((set_mask | clear_mask) & V_NAMEREF),
                                   export_mode || readonly_mode);
                if (inherit_from && v && v != inherit_from && !(v->attrs & (V_ARRAY | V_ASSOC))) {
                        free(v->value);
                        v->value = inherit_from->value
                                       ? xstrdup(inherit_from->value)
                                       : NULL;
                }
                free(base);
                if (!v) {
                        if (print_mode)
                                warnx_("declare: %s: not found", arg);
                        status = 1;
                        continue;
                }
                /* bash ignores the other flags when -p has names */
                if (!print_mode && (set_mask & V_NAMEREF) && v->value) {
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
                if (!print_mode && br && !(v->attrs & (V_ARRAY | V_ASSOC)) &&
                    !v->value)
                        v->attrs |= V_ARRAY; /* declare a[5] creates an array */
                int sm = set_mask;
                if (readonly_mode)
                        sm &= ~(V_ARRAY | V_ASSOC); /* bash only marks readonly */
                if (!print_mode && apply_attrs(sh, v, sm, clear_mask))
                        status = 1;
                if (print_mode)
                        print_decl(v);
        }
        return status;
}

int bi_declare(shell* sh, int argc, char** argv)
{
        return declare_core(sh, argc, argv, 0, 0, 0);
}

int bi_typeset(shell* sh, int argc, char** argv)
{
        return declare_core(sh, argc, argv, 0, 0, 0);
}

int bi_local(shell* sh, int argc, char** argv)
{
        return declare_core(sh, argc, argv, 1, 0, 0);
}

static int decl_p_names(shell* sh, int argc, char** argv, int export_mode,
                        int readonly_mode);

int bi_export(shell* sh, int argc, char** argv)
{
        return decl_p_names(sh, argc, argv, 1, 0);
}

/* readonly/export: bash ignores -p when names are given */
static int decl_p_names(shell* sh, int argc, char** argv, int export_mode,
                        int readonly_mode)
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
        char** av = xmalloc((size_t)argc * sizeof(char*));
        char** owned = xcalloc((size_t)argc, sizeof(char*));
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
                for (const char* q = argv[i] + 1; *q; q++)
                        if (*q != 'p')
                                sb_putc(&b, *q);
                if (b.s && b.len > 1) {
                        char* s = sb_finish(&b);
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

int bi_readonly(shell* sh, int argc, char** argv)
{
        return decl_p_names(sh, argc, argv, 0, 1);
}

static int unset_element(shell* sh, var* v, const char* sub)
{
        if (!(v->attrs & V_ASSOC) && (!strcmp(sub, "@") || !strcmp(sub, "*"))) {
                /* bash: unset a[@] empties the whole indexed array */
                var_array_clear(v);
        } else if (v->attrs & V_ASSOC) {
                char* subexp = expand_to_string(sh, sub);
                for (size_t i = 0; i < v->assoc_len; i++) {
                        if (!strcmp(v->assoc[i].key, subexp)) {
                                free(v->assoc[i].key);
                                free(v->assoc[i].val);
                                memmove(&v->assoc[i], &v->assoc[i + 1],
                                        (v->assoc_len - i - 1) * sizeof(*v->assoc));
                                v->assoc_len--;
                                break;
                        }
                }
                free(subexp);
        } else {
                int err = 0;
                char* subexp = expand_to_string(sh, sub);
                intmax_t idx = arith_eval(sh, subexp, &err);
                if (err)
                        sh_arith_error(sh, "%s: %s", subexp,
                                       err == 2 ? "division by 0" : "arithmetic syntax error");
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

static void unset_entry(shell* sh, const char* name, int mode_n)
{
        for (var_scope* s = sh->scope; s; s = s->parent) {
                var* vv = var_find_local_raw(s, name);
                if (!vv)
                        continue;
                /* bash keeps the binding (as unset) for the current
                 * function's locals; for outer scopes it removes it unless
                 * localvar_unset is enabled */
                if (s->parent && !mode_n &&
                    (s == sh->function_scope || sh->shopt_localvar_unset)) {
                        var_clear(vv);
                        vv->attrs = 0;
                } else {
                        var_remove(s, name);
                }
                break;
        }
}

int bi_unset(shell* sh, int argc, char** argv)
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
                for (char* q = argv[argi] + 1; *q; q++) {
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
        for (; argi < argc; argi++) {
                char* name = argv[argi];
                char* sub = NULL;
                char* br = strchr(name, '[');
                if (br && !mode_f) {
                        char* rb = strrchr(br, ']');
                        if (rb) {
                                *rb = 0;
                                sub = br + 1;
                                *br = 0;
                        }
                }
                if (!mode_f && !sub && !strcmp(name, "BASH_SOURCE")) {
                        warnx_("unset: %s: cannot unset", name);
                        status = 1;
                        continue;
                }
                if (!mode_f && !sub && (!strcmp(name, "UID") || !strcmp(name, "EUID") ||
                                        !strcmp(name, "PPID") || !strcmp(name, "BASH_VERSINFO") ||
                                        !strcmp(name, "SHELLOPTS") || !strcmp(name, "BASHOPTS"))) {
                        warnx_("%s: cannot unset: readonly variable", name);
                        status = 1;
                        continue;
                }
                if (!mode_f && !mode_n && !sub && !strcmp(name, "FUNCNAME")) {
                        /* bash: FUNCNAME is gone for good */
                        sh->funcname_disabled = 1;
                        unset_entry(sh, name, 0);
                        continue;
                }
                /* unset of a nameref unsets the referenced variable (bash) */
                var* raw = var_find_raw(sh->scope, name);
                if (!mode_f && !mode_n && raw && (raw->attrs & V_NAMEREF)) {
                        char* rsub = NULL;
                        var* tv = var_resolve(sh->scope, name, sub, &rsub);
                        if (tv && (tv->attrs & V_READONLY)) {
                                warnx_("%s: cannot unset: readonly variable", name);
                                status = 1;
                        } else if (tv) {
                                if (rsub)
                                        status |= unset_element(sh, tv, rsub);
                                else
                                        unset_entry(sh, tv->name, 0);
                        }
                        free(rsub);
                        continue;
                }

                var* v = mode_n ? var_find_raw(sh->scope, name) : var_find(sh->scope, name);
                if (!mode_f && v) {
                        if (mode_n && !(v->attrs & V_NAMEREF))
                                continue; /* -n only acts on namerefs (bash) */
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
                                status |= unset_element(sh, v, sub);
                        } else {
                                unset_entry(sh, name, mode_n);
                        }
                } else if (mode_f || !mode_v) {
                        if (sh_unset_function(sh, name))
                                status = 1;
                }
        }
        return status;
}
