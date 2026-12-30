// vim: set sw=8 ts=8 et:
#ifndef SH_ARITH_H
#define SH_ARITH_H

#include "shell.h"

/* Evaluate a bash arithmetic expression. *err set to 1 on error. */
intmax_t arith_eval(shell* nonnull sh, const char* nonnull expr, int* nullable err);
static inline const char* nonnull arith_err_text(int err)
{
        return err == 2   ? "division by 0"
               : err == 7 ? "expression recursion level exceeded"
                          : "arithmetic syntax error";
}
/* like arith_eval, for an expression already shell-expanded by the caller (let) */
intmax_t arith_eval_expanded(shell* nonnull sh, const char* nonnull expr, int* nullable err);

/* type definitions */
typedef struct atok {
        enum { AT_END,
               AT_NUM,
               AT_NAME,
               AT_OP } type;
        intmax_t num;
        const char* nullable name; /* span into the expression text */
        size_t name_len;
        const char* nullable sub; /* NULL = no subscript */
        size_t sub_len;
        char op[4];
} atok;

typedef struct ap {
        shell* nonnull sh;
        const char* nonnull p;
        atok t;
        int err;
        int depth;
        int rec; /* grammar recursion depth */
        int expanded; /* expression was already shell-expanded (let) */
        int noeval;
        const char* nullable err_name; /* err == 5: the unbound variable */
        size_t err_name_len;
} ap;

typedef struct aval {
        intmax_t val;
        var* nullable v;
        char* nullable key;
        intmax_t idx;
        const char* nullable name; /* pending lvalue name when v is unset */
        size_t name_len;
        int lval;
        int is_assoc;
        int has_idx;
        int defer_idx; /* array subscript evaluated after the RHS */
        int bad_sub;   /* empty arithmetic subscript: report but do not store */
        const char* nullable sub; /* deferred subscript text */
        size_t sub_len;
        int unset; /* read of a variable that does not exist (nounset) */
} aval;

#endif
