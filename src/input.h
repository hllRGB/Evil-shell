// vim: set sw=8 ts=8 et:
#ifndef SH_INPUT_H
#define SH_INPUT_H

#include "util.h"

/* A stack of input sources. The shell reads from the top; an exhausted
 * STRING source is popped, an FD source stays until real EOF. */
typedef enum {
        INPUT_STRING,
        INPUT_FD,
} input_kind;

typedef struct input_source {
        input_kind kind;
        union {
                struct {
                        const char* nonnull text;
                        size_t len;
                        size_t pos;
                } str;
                struct {
                        int fd;
                        int own; /* duplicated: close when the source pops */
                        int seekable;
                        char buf[4096];
                        size_t pos, len;
                } fd;
        } u;
        struct input_source* nullable next;
} input_source;

void input_push_string(input_source * nullable * nonnull stack, const char* nonnull text,
                       size_t len);
void input_push_fd(input_source * nullable * nonnull stack, int fd);
/* drop the top source (no-op on an empty stack) */
void input_pop(input_source * nullable * nonnull stack);
/* free the whole stack */

/* Append the next line (including its newline, if any) to OUT.
 * Returns the number of bytes appended, or -1 at end of input.
 * With a non-NULL LIMIT, never reads from LIMIT or below it. */
ssize_t input_getline_until(input_source * nullable * nonnull stack,
                            const input_source* nullable limit, strbuf* nonnull out);
/* Append the next chunk to OUT. For a private seekable file source (fd != 0,
 * invisible to child commands and never synced back) bulk-read whole lines at
 * once, ending on a newline so the parser's slice never splits a construct;
 * otherwise fall back to one line. */
ssize_t input_getchunk_until(input_source * nullable * nonnull stack,
                             const input_source* nullable limit, strbuf* nonnull out);

/* Give unconsumed buffered bytes back to every seekable fd source.
 * Call before running a command that may read the same fd. */
void input_sync(input_source* nullable stack);

#endif
