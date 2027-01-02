// vim: set sw=8 ts=8 et:
#ifndef SH_UTIL_H
#define SH_UTIL_H

#include "common.h"
#include "memm.h"

/* ---- arena (memm-backed) ---- */
typedef STAREA_T arena;
typedef STCHECKPOINT_T arena_checkpoint;

void arena_init(arena* nonnull a);
void* nonnull arena_alloc(arena* nonnull a, size_t n);
char* nonnull arena_strdup(arena* nonnull a, const char* nonnull s);
char* nonnull arena_strndup(arena* nonnull a, const char* nonnull s, size_t n);
void arena_reset(arena* nonnull a);
void arena_destroy(arena* nonnull a);
arena_checkpoint arena_save(arena* nonnull a);
void arena_restore(arena* nonnull a, arena_checkpoint cp);

/* ---- string buffer ---- */
typedef struct strbuf {
        char* nullable s;
        size_t len;
        size_t cap;
} strbuf;

void sb_init(strbuf* nonnull b);
void sb_putc(strbuf* nonnull b, int c);
void sb_putn(strbuf* nonnull b, const char* nonnull s, size_t n);
void sb_puts(strbuf* nonnull b, const char* nonnull s);
void sb_printf(strbuf* nonnull b, const char* nonnull fmt, ...) PRINTF_FMT(2, 3);
char* nonnull sb_finish(strbuf* nonnull b);
void sb_free(strbuf* nonnull b);
char* nonnull sh_quote_single(const char* nonnull s);
unsigned char* nonnull sh_lower_qmask(const char* nonnull pat, const unsigned char* nullable q,
                                      const char* nonnull low);

/* ---- string vector ---- */
typedef struct strvec {
        char* nullable* nullable v;
        size_t len;
        size_t cap;
        arena* nullable a;  /* scratch arena: the v array is not freed */
        int elems_in_arena; /* element strings live in the arena */
} strvec;

void sv_init(strvec* nonnull sv);
void sv_push(strvec* nonnull sv, char* nonnull s);
static inline void sv_push_owned(strvec* nonnull sv, char* nonnull s)
{
        sv_push(sv, s);
}
void sv_free(strvec* nonnull sv);

/* ---- quote-aware scanning helpers ----
 * All take [p, end) and return a pointer into it. A NULL end means
 * "until NUL". */
const char* nonnull scan_skip_sq(const char* nonnull p, const char* nullable end);
const char* nonnull scan_skip_dq(const char* nonnull p, const char* nullable end);
/* like scan_skip_dq, but *ERR is set when the closing quote is missing or
 * a ${...} inside it is malformed */
const char* nonnull scan_skip_dq_ex(const char* nonnull p, const char* nullable end,
                                    int* nullable err);
const char* nonnull scan_skip_bt(const char* nonnull p, const char* nullable end);
const char* nonnull scan_skip_dollar(const char* nonnull p, const char* nullable end);
const char* nonnull scan_skip_group(const char* nonnull p, const char* nullable end,
                                    int open, int close);
/* skip an array subscript: P starts just after '[', returns just past the
 * matching ']' (or END). Quotes, escapes, backticks, $... and nested
 * brackets are skipped with the shared primitives. */
const char* nonnull scan_skip_subscript(const char* nonnull p, const char* nullable end);
/* comments: '#' starts a comment inside ( ) groups (command substitutions) */
const char* nonnull scan_skip_group_ex(const char* nonnull p, const char* nullable end,
                                       int open, int close, int comments);
/* scan the body of ${...} (P is just past the '{') with bash's DOLBRACE
 * state machine; returns the position after the matching '}' or END.
 * *ERR (when given) is set for an unterminated quote or a missing '}'. */
const char* nonnull scan_dolbrace(const char* nonnull p, const char* nullable end,
                                  int* nullable err);
/* ---- search path ---- */

/* the compiled-in default when $PATH is unset (bash's DEFAULT_PATH_VALUE) */
#define SH_DEFAULT_PATH "/usr/local/sbin:/usr/local/bin:/usr/bin"

/* Incremental split of a colon-separated search path: returns a malloc'ed
 * "dir/name" for the next element (an empty element means "."), or NULL at
 * the end. *cursor is caller-owned; start it at PATH. */
char* nullable path_search_next(const char* nonnull path,
                                const char* nullable* nonnull cursor,
                                const char* nonnull name);

/* ---- multibyte helpers (locale-aware, invalid bytes count as 1) ---- */
size_t mb_char_bytes(const char* nonnull s);
size_t mb_str_len(const char* nonnull s);
size_t mb_byte_off(const char* nonnull s, size_t char_idx);

/* first char after ${ that makes it a command substitution (bash) */
static inline int funsub_char(int c)
{
        return c == ' ' || c == '\t' || c == '\n' || c == '|' || c == '(';
}

/* read FD to EOF into a heap string; strip_nl trims trailing newlines */
char* nonnull read_fd_strip_newlines(int fd, int strip_nl);

/* ---- escape decoding ---- */
/* shared hex-escape digit reader for echo -e / printf / $'...'; max is 2 for
 * \x, 4 for \u, 8 for \U; returns digits consumed and advances *pp */
int hex_escape_parse(const char* nonnull* nonnull pp, int max, unsigned long* nonnull out);
char* nonnull decode_escapes(const char* nonnull s);
/* stdout quoting helpers shared by declare -p and set output (util.c) */
void sh_print_ctrl_quoted(const char* nonnull s);
void sh_print_sq_quoted(const char* nonnull s);
void sh_print_dq_quoted(const char* nonnull s);
/* append S in $'...' form to B; esc_as_e=1 spells ESC as \E (printf %q) */
void sb_puts_ansi_c(strbuf* nonnull b, const char* nonnull s, int esc_as_e);
/* decode a $'...' body; p points after the opening quote, out_end after close */
char* nonnull ansi_c_decode(const char* nonnull p, const char* nonnull end,
                            const char* nonnull* nonnull out_end);

/* heap copy converted to lowercase (byte-wise; non-ASCII bytes unchanged) */
char* nonnull str_tolower_dup(const char* nonnull s);

/* strict integer parsing: whole string must be consumed and fit [min,max] */
int sh_parse_int(const char* nonnull s, int base, intmax_t min, intmax_t max,
                 intmax_t* nonnull out);
int sh_parse_uint(const char* nonnull s, int base, uintmax_t max,
                  uintmax_t* nonnull out);
/* shared test/[[ ]] numeric comparison and -t FD operand check */
int sh_int_compare(intmax_t x, intmax_t y, const char* nonnull op);
int sh_tty_fd_test(const char* nonnull arg, int* nonnull bad);

/* qsort wrapper: never calls qsort with a NULL base / zero count */
void sh_qsort(void* nullable base, size_t n, size_t sz,
              int (*nonnull cmp)(const void* nonnull, const void* nonnull));

/* qsort comparator for arrays of char* */
int str_ptr_cmp(const void* nonnull a, const void* nonnull b);

#endif
