// vim: set sw=8 ts=8 et:
#include "builtins.h"

#include "arith.h"

static int mtim_cmp(const struct stat* nonnull a, const struct stat* nonnull b);
static int t_unary(shell* nonnull sh, int* nonnull errp, const char* nonnull op, const char* nonnull arg);
static int test_int(const char* nonnull s, intmax_t* nonnull out);
static int t_binary(shell* nonnull sh, const char* nonnull cmdname, const char* nonnull a, const char* nonnull op,
                    const char* nonnull b, int* nonnull errp);
static int t_or(texpr* nonnull t);
static int t_prim(texpr* nonnull t);
static int t_not(texpr* nonnull t);
static int t_and(texpr* nonnull t);

/* one-letter file/string test, shared with [[ ]] (-1: not a test) */
int sh_file_test(char o, const char* nonnull arg);

static int mtim_cmp(const struct stat* nonnull a, const struct stat* nonnull b)
{
        if (a->st_mtim.tv_sec != b->st_mtim.tv_sec)
                return a->st_mtim.tv_sec > b->st_mtim.tv_sec ? 1 : -1;
        if (a->st_mtim.tv_nsec != b->st_mtim.tv_nsec)
                return a->st_mtim.tv_nsec > b->st_mtim.tv_nsec ? 1 : -1;
        return 0;
}

static int t_unary(shell* nonnull sh, int* nonnull errp, const char* nonnull op, const char* nonnull arg)
{
        int error = 0;
        int sp = shell_unary_special(sh, op, arg, &error);
        if (error) {
                *errp = 1;
                return 0;
        }
        if (sp >= 0)
                return sp;
        if (op[0] != '-' || !op[1] || op[2])
                return -1;
        char o = op[1];
        if (o == 't') {
                intmax_t fd = 0;
                if (!sh_parse_int(arg, 10, INTMAX_MIN, INTMAX_MAX, &fd)) {
                        warnx_("%s: integer expected", arg);
                        *errp = 1;
                        return 0;
                }
                if (fd < INT_MIN || fd > INT_MAX)
                        return 0;
                return isatty((int)fd) == 1;
        }
        return sh_file_test(o, arg);
}

/* strict integer operand for test(1) comparisons (bash) */
static int test_int(const char* nonnull s, intmax_t* nonnull out)
{
        char* nullable end = NULL;
        errno = 0;
        intmax_t v = strtoimax(s, &end, 10);
        while (end && *end && isspace((unsigned char)*end))
                end++; /* bash tolerates trailing whitespace */
        if (errno == ERANGE || end == s || (end && *end))
                return 0;
        *out = v;
        return 1;
}

static int t_binary(shell* nonnull sh, const char* nonnull cmdname, const char* nonnull a, const char* nonnull op,
                    const char* nonnull b, int* nonnull errp)
{
        if (!strcmp(op, "=") || !strcmp(op, "=="))
                return !strcmp(a, b);
        if (!strcmp(op, "!="))
                return strcmp(a, b) != 0;
        if (!strcmp(op, "<"))
                return strcmp(a, b) < 0;
        if (!strcmp(op, ">"))
                return strcmp(a, b) > 0;
        if (!strcmp(op, "-nt") || !strcmp(op, "-ot") || !strcmp(op, "-ef"))
                return sh_file_cmp(a, op, b);
        if (!strcmp(op, "-eq") || !strcmp(op, "-ne") || !strcmp(op, "-lt") ||
            !strcmp(op, "-le") || !strcmp(op, "-gt") || !strcmp(op, "-ge")) {
                intmax_t x, y;
                if (!test_int(a, &x) || !test_int(b, &y)) {
                        warnx_("%s: %s: integer expected", cmdname,
                               test_int(a, &x) ? b : a);
                        *errp = 2; /* already reported */
                        return 0;
                }
                if (!strcmp(op, "-eq"))
                        return x == y;
                if (!strcmp(op, "-ne"))
                        return x != y;
                if (!strcmp(op, "-lt"))
                        return x < y;
                if (!strcmp(op, "-le"))
                        return x <= y;
                if (!strcmp(op, "-gt"))
                        return x > y;
                return x >= y;
        }
        return -1;
}

static int t_prim(texpr* nonnull t)
{
        if (t->pos >= t->argc)
                return 0;
        if (!strcmp(t->argv[t->pos], "(")) {
                t->pos++;
                int v = 0;
                if (t->depth >= 512) {
                        t->err = 1;
                        t->pos = t->argc;
                        return 0;
                }
                t->depth++;
                v = t_or(t);
                t->depth--;
                if (t->pos < t->argc && !strcmp(t->argv[t->pos], ")"))
                        t->pos++;
                else
                        t->err = 1;
                return v;
        }
        if (t->argc - t->pos >= 3) {
                int r = t_binary(t->sh, t->cmdname, t->argv[t->pos], t->argv[t->pos + 1],
                                 t->argv[t->pos + 2], &t->err);
                if (r >= 0) {
                        t->pos += 3;
                        return r;
                }
        }
        if (t->argc - t->pos >= 2) {
                int r = t_unary(t->sh, &t->err, t->argv[t->pos], t->argv[t->pos + 1]);
                if (r >= 0) {
                        t->pos += 2;
                        return r;
                }
        }
        int v = t->argv[t->pos][0] != 0;
        t->pos++;
        return v;
}

static int t_not(texpr* nonnull t)
{
        if (t->pos < t->argc && !strcmp(t->argv[t->pos], "!")) {
                t->pos++;
                if (t->depth >= 512) {
                        t->err = 1;
                        t->pos = t->argc;
                        return 0;
                }
                t->depth++;
                int v = !t_not(t);
                t->depth--;
                return v;
        }
        return t_prim(t);
}

static int t_and(texpr* nonnull t)
{
        int v = t_not(t);
        while (t->pos < t->argc) {
                if (!strcmp(t->argv[t->pos], ")"))
                        break;
                if (!strcmp(t->argv[t->pos], "-o"))
                        break;
                if (!strcmp(t->argv[t->pos], "-a"))
                        t->pos++;
                else {
                        t->err = 1;
                        break;
                }
                int r = t_not(t);
                v = v && r;
        }
        return v;
}

static int t_or(texpr* nonnull t)
{
        int v = t_and(t);
        while (t->pos < t->argc && !strcmp(t->argv[t->pos], "-o")) {
                t->pos++;
                int r = t_and(t);
                v = v || r;
        }
        return v;
}

int sh_file_test(char o, const char* nonnull arg)
{
        struct stat st;
        switch (o) {
        case 'a':
        case 'e':
                return stat(arg, &st) == 0;
        case 'b':
                return stat(arg, &st) == 0 && S_ISBLK(st.st_mode);
        case 'c':
                return stat(arg, &st) == 0 && S_ISCHR(st.st_mode);
        case 'd':
                return stat(arg, &st) == 0 && S_ISDIR(st.st_mode);
        case 'f':
                return stat(arg, &st) == 0 && S_ISREG(st.st_mode);
        case 'g':
                return stat(arg, &st) == 0 && (st.st_mode & S_ISGID);
        case 'h':
        case 'L':
                return lstat(arg, &st) == 0 && S_ISLNK(st.st_mode);
        case 'k':
                return stat(arg, &st) == 0 && (st.st_mode & S_ISVTX);
        case 'p':
                return stat(arg, &st) == 0 && S_ISFIFO(st.st_mode);
        case 'r':
                return access(arg, R_OK) == 0;
        case 's':
                return stat(arg, &st) == 0 && st.st_size > 0;
        case 'u':
                return stat(arg, &st) == 0 && (st.st_mode & S_ISUID);
        case 'w':
                return access(arg, W_OK) == 0;
        case 'x':
                return access(arg, X_OK) == 0;
        case 'G':
                return stat(arg, &st) == 0 && st.st_gid == getegid();
        case 'N':
                return stat(arg, &st) == 0 && (st.st_mtime > st.st_atime);
        case 'O':
                return stat(arg, &st) == 0 && st.st_uid == geteuid();
        case 'S':
                return stat(arg, &st) == 0 && S_ISSOCK(st.st_mode);
        case 'n':
                return arg[0] != 0;
        case 'z':
                return arg[0] == 0;
        default:
                return -1;
        }
}

/* -nt/-ot/-ef for [[ ]] and test(1) (-1: not a file comparison) */
int sh_file_cmp(const char* nonnull a, const char* nonnull op, const char* nonnull b)
{
        if (strcmp(op, "-nt") && strcmp(op, "-ot") && strcmp(op, "-ef"))
                return -1;
        struct stat sa, sb;
        int ha = stat(a, &sa) == 0;
        int hb = stat(b, &sb) == 0;
        if (!strcmp(op, "-ef"))
                return ha && hb && sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
        if (!strcmp(op, "-nt")) {
                if (!ha)
                        return 0;
                if (!hb)
                        return 1;
                return mtim_cmp(&sa, &sb) > 0;
        }
        if (!hb)
                return 0;
        if (!ha)
                return 1;
        return mtim_cmp(&sa, &sb) < 0;
}

int bi_test(shell* nonnull sh, int argc, char* nullable* nonnull argv)
{
        int is_bracket = !strcmp(argv[0], "[");
        int ac = argc - 1;
        char* nullable* nonnull av = argv + 1;
        if (is_bracket) {
                if (ac < 1 || strcmp(av[ac - 1], "]") != 0) {
                        warnx_("[: missing `]'");
                        return 2;
                }
                ac--;
        }
        if (ac == 0)
                return 1;
        const char* nonnull nm = is_bracket ? "[" : "test";
        if (ac == 1)
                return av[0][0] ? 0 : 1; /* one argument: true when non-null */
        if (ac == 2) {
                /* POSIX argument-count rules */
                if (!strcmp(av[0], "!"))
                        return av[1][0] ? 1 : 0;
                int err = 0;
                int r = t_unary(sh, &err, av[0], av[1]);
                if (err)
                        return 2;
                if (r >= 0)
                        return r ? 0 : 1;
                warnx_("%s: %s: unary operator expected", nm, av[0]);
                return 2;
        }
        if (ac == 3) {
                int err = 0;
                int r = t_binary(sh, nm, av[0], av[1], av[2], &err);
                if (err)
                        return 2;
                if (r >= 0)
                        return r ? 0 : 1;
                if (!strcmp(av[0], "!")) {
                        if (!strcmp(av[1], "!"))
                                return av[2][0] ? 0 : 1;
                        int r2 = 0;
                        int r1 = t_unary(sh, &r2, av[1], av[2]);
                        if (r2)
                                return 2;
                        if (r1 < 0) {
                                warnx_("%s: %s: unary operator expected", nm, av[1]);
                                return 2;
                        }
                        return r1 ? 1 : 0;
                }
                if (!strcmp(av[0], "(") && !strcmp(av[2], ")"))
                        return av[1][0] ? 0 : 1;
                /* bash reads `[ -z -a ] ]' as -z AND ]: each side is a
                 * one-argument expression (non-empty string) */
                if (!strcmp(av[1], "-a"))
                        return (av[0][0] && av[2][0]) ? 0 : 1;
                if (!strcmp(av[1], "-o"))
                        return (av[0][0] || av[2][0]) ? 0 : 1;
                warnx_("%s: %s: binary operator expected", nm, av[1]);
                return 2;
        }
        texpr t = {sh, ac, av, 0, 0, nm, 0};
        int v = t_or(&t);
        if (t.err || t.pos != ac) {
                if (t.err != 2) /* 2: already reported */
                        warnx_("%s: syntax error", is_bracket ? "[" : "test");
                return 2;
        }
        return v ? 0 : 1;
}
