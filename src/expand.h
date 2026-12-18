#ifndef SH_EXPAND_H
#define SH_EXPAND_H

#include "shell.h"

#define XF_SPLIT 0x01
#define XF_GLOB 0x02
#define XF_TILDE 0x04
#define XF_ASSIGN 0x08

void expand_word(shell *sh, const char *text, int flags, strvec *out);
/* structured variants: use the compiled word IR when present */
void expand_word_ir(shell *sh, word *w, int flags, strvec *out);
char *expand_word_to_string_ir(shell *sh, word *w);
char *expand_pattern(shell *sh, const char *text, unsigned char **qmask);
char *expand_pattern_word(shell *sh, word *w, unsigned char **qmask);
char *expand_assignment_value(shell *sh, const char *rhs);
char *expand_heredoc(shell *sh, const char *body);
char *expand_to_string(shell *sh, const char *text);
/* assign value to name or name[sub], following namerefs */
void assign_name_value(shell *sh, const char *name_with_sub, const char *value);

#endif
