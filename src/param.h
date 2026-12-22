// vim: set sw=8 ts=8 et:
#ifndef SH_PARAM_H
#define SH_PARAM_H

#include "common.h"

/* Parsed `${...}` prefix: name, optional subscript, length/indirect flags
 * and the operator position. */
typedef struct sh_param_ref {
        char name[256];
        char sub[1024];
        int has_sub;
        int length;   /* ${#...} */
        int indirect; /* ${!...} */
        int overflow; /* name or sub did not fit: the text is unusable */
        size_t op_start;
        size_t arg_start;
} SH_PARAM_REF;

void sh_param_parse(const char* nonnull s, size_t n, SH_PARAM_REF* nonnull r);

/* Parse the operator at inner[op_start]. Fills op ("", ":-", "##", "//",
 * "@Q", ...) and returns the index of the operator argument. */
size_t sh_param_op(const char* nonnull inner, size_t n, size_t op_start,
                   char* nonnull op);

#endif
