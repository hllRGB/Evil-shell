// vim: set sw=8 ts=8 et:
#ifndef SH_EXPAND_H
#define SH_EXPAND_H

#include "shell.h"

#define XF_SPLIT 0x01
#define XF_GLOB 0x02
#define XF_TILDE 0x04
#define XF_ASSIGN 0x08
#define XF_CASE 0x10

void expand_word(shell* nonnull sh, const char* nonnull text, int flags, strvec* nonnull out);
/* structured variants: use the compiled word IR when present */
void expand_word_ir(shell* nonnull sh, const word* nullable w, int flags, strvec* nonnull out);
char* nonnull expand_word_to_string_ir(shell* nonnull sh, const word* nullable w);
char* nonnull expand_pattern(shell* nonnull sh, const char* nonnull text,
                             unsigned char* nonnull* nonnull qmask);
char* nonnull expand_pattern_word(shell* nonnull sh, const word* nullable w,
                                  unsigned char* nonnull* nonnull qmask);
char* nonnull expand_assignment_value(shell* nonnull sh, const char* nonnull rhs);
char* nonnull expand_to_string(shell* nonnull sh, const char* nonnull text);

/* does TEXT need the word-expansion pass before being used as arithmetic?
 * a plain expression can go straight to arith_eval. */
int expand_text_needs_pass(const char* nonnull text);
/* assign value to name or name[sub], following namerefs */
void assign_name_value(shell* nonnull sh, const char* nonnull name_with_sub, const char* nonnull value);
/* expand bash prompt escapes (\u \h \w \$ ...), shared by PS1 and ${x@P} */
char* nonnull sh_prompt_expand(shell* nonnull sh, const char* nonnull s);

#endif
