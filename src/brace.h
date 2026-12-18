#ifndef SH_BRACE_H
#define SH_BRACE_H

#include "util.h"

/* Expand all brace expressions in text (bash brace_gobbler semantics).
 * Always appends at least one word (the original text if nothing expands). */
void brace_expand(const char *text, strvec *out);

#endif
