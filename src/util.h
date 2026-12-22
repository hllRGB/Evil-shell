// vim: set sw=8 ts=8 et:
#ifndef SH_UTIL_H
#define SH_UTIL_H

#include "common.h"
#include "memm.h"

/* ---- arena (memm-backed) ---- */
typedef STAREA_T arena;
typedef STCHECKPOINT_T arena_checkpoint;

void arena_init(arena* a);
void* arena_alloc(arena* a, size_t n);
char* arena_strdup(arena* a, const char* s);
char* arena_strndup(arena* a, const char* s, size_t n);
void arena_reset(arena* a);
void arena_destroy(arena* a);
arena_checkpoint arena_save(arena* a);
void arena_restore(arena* a, arena_checkpoint cp);

/* ---- string buffer ---- */
typedef struct strbuf {
        char* s;
        size_t len;
        size_t cap;
} strbuf;

void sb_init(strbuf* b);
void sb_putc(strbuf* b, int c);
void sb_putn(strbuf* b, const char* s, size_t n);
void sb_puts(strbuf* b, const char* s);
void sb_printf(strbuf* b, const char* fmt, ...) PRINTF_FMT(2, 3);
char* sb_finish(strbuf* b);
void sb_free(strbuf* b);

/* ---- string vector ---- */
typedef struct strvec {
        char** v;
        size_t len;
        size_t cap;
} strvec;

void sv_init(strvec* sv);
void sv_push(strvec* sv, char* s);
void sv_push_owned(strvec* sv, char* s);
void sv_free(strvec* sv);

/* ---- quote-aware scanning helpers ----
 * All take [p, end) and return a pointer into it. A NULL end means
 * "until NUL". */
const char* scan_skip_sq(const char* p, const char* end);
const char* scan_skip_dq(const char* p, const char* end);
const char* scan_skip_bt(const char* p, const char* end);
const char* scan_skip_dollar(const char* p, const char* end);
const char* scan_skip_group(const char* p, const char* end, int open, int close);
/* comments: '#' starts a comment inside ( ) groups (command substitutions) */
const char* scan_skip_group_ex(const char* p, const char* end, int open, int close,
                               int comments);
/* find the closing `))` of an arithmetic context starting at p (after `((`) */
const char* scan_dparen_end(const char* p, const char* end);

/* ---- search path ---- */

/* the compiled-in default when $PATH is unset (bash's DEFAULT_PATH_VALUE) */
#define SH_DEFAULT_PATH "/usr/local/sbin:/usr/local/bin:/usr/bin"

/* Incremental split of a colon-separated search path: returns a malloc'ed
 * "dir/name" for the next element (an empty element means "."), or NULL at
 * the end. *cursor is caller-owned; start it at PATH. */
char* nullable path_search_next(const char* nonnull path, const char** nonnull cursor,
                                const char* nonnull name);

/* ---- multibyte helpers (locale-aware, invalid bytes count as 1) ---- */
size_t mb_char_bytes(const char* s);
size_t mb_str_len(const char* s);
size_t mb_byte_off(const char* s, size_t char_idx);

/* first char after ${ that makes it a command substitution (bash) */
static inline int funsub_char(int c)
{
        return c == ' ' || c == '\t' || c == '\n' || c == '|' || c == '(';
}

/* ---- escape decoding ---- */
char* decode_escapes(const char* s);
/* decode a $'...' body; p points after the opening quote, out_end after close */
char* ansi_c_decode(const char* p, const char* end, const char** out_end);

/* heap copy converted to lowercase (byte-wise; non-ASCII bytes unchanged) */
char* nonnull str_tolower_dup(const char* nonnull s);

/* qsort comparator for arrays of char* */
int str_ptr_cmp(const void* nonnull a, const void* nonnull b);

#endif
