// vim: set sw=8 ts=8 et:
#include "input.h"

#include <errno.h>
#include <unistd.h>

static int fd_fill(input_source* nonnull s);
static ssize_t fd_getline(input_source* nonnull s, strbuf* nonnull out);
static ssize_t fd_getchunk_lines(input_source* nonnull s, strbuf* nonnull out);

static int fd_fill(input_source* nonnull s)
{
        size_t want = s->u.fd.seekable ? sizeof(s->u.fd.buf) : 1;
        for (;;) {
                ssize_t n = read(s->u.fd.fd, s->u.fd.buf, want);
                if (n < 0 && errno == EINTR)
                        continue;
                if (n <= 0) {
                        s->u.fd.pos = s->u.fd.len = 0;
                        return 0;
                }
                s->u.fd.pos = 0;
                s->u.fd.len = (size_t)n;
                return 1;
        }
}

static ssize_t fd_getline(input_source* nonnull s, strbuf* nonnull out)
{
        size_t got = 0;
        for (;;) {
                if (s->u.fd.pos == s->u.fd.len && !fd_fill(s))
                        break;
                char c = s->u.fd.buf[s->u.fd.pos++];
                sb_putc(out, c);
                got++;
                if (c == '\n')
                        break;
        }
        return got ? (ssize_t)got : -1;
}

/* Bulk-read a private seekable script fd, but only hand back whole lines:
 * scan back from the end of the block to the last '\n' and keep the trailing
 * partial line in s->u.fd.buf for the next fetch.  The parser's slice then
 * always ends on a line boundary, so comments, ${...} and [[ ... ]] never get
 * cut in half by a fetch boundary.  Returns bytes appended, or -1 at EOF. */
static ssize_t fd_getchunk_lines(input_source* nonnull s, strbuf* nonnull out)
{
        size_t got = 0;
        for (;;) {
                /* move any leftover partial line to the front, then top up */
                size_t rem = s->u.fd.len - s->u.fd.pos;
                if (rem == sizeof(s->u.fd.buf)) {
                        /* a single line longer than the buffer: flush it and
                         * keep reading until a newline or real EOF */
                        sb_putn(out, s->u.fd.buf + s->u.fd.pos, rem);
                        got += rem;
                        s->u.fd.pos = s->u.fd.len = 0;
                        continue;
                }
                if (rem)
                        memmove(s->u.fd.buf, s->u.fd.buf + s->u.fd.pos, rem);
                s->u.fd.pos = 0;
                ssize_t n = read(s->u.fd.fd, s->u.fd.buf + rem, sizeof(s->u.fd.buf) - rem);
                if (n < 0 && errno == EINTR)
                        continue;
                if (n < 0)
                        n = 0;
                size_t len = rem + (size_t)n;
                s->u.fd.len = len;
                /* last newline in the block */
                size_t k = len;
                while (k > 0 && s->u.fd.buf[k - 1] != '\n')
                        k--;
                if (k > 0) {
                        sb_putn(out, s->u.fd.buf, k);
                        got += k;
                        /* keep the trailing partial line */
                        memmove(s->u.fd.buf, s->u.fd.buf + k, len - k);
                        s->u.fd.pos = 0;
                        s->u.fd.len = len - k;
                        return (ssize_t)got;
                }
                /* no newline in the entire block: a single line > buf size.
                 * Flush it and keep reading until a newline or EOF arrives. */
                if (len) {
                        sb_putn(out, s->u.fd.buf, len);
                        got += len;
                        s->u.fd.pos = s->u.fd.len = 0;
                }
                if (n <= 0)
                        return got ? (ssize_t)got : -1;
        }
}

void input_push_string(input_source * nullable * nonnull stack, const char* nonnull text,
                       size_t len)
{
        input_source* nonnull s = xcalloc(1, sizeof(*s));
        s->kind = INPUT_STRING;
        s->u.str.text = text;
        s->u.str.len = len;
        s->next = *stack;
        *stack = s;
}

void input_push_fd(input_source * nullable * nonnull stack, int fd)
{
        input_source* nonnull s = xcalloc(1, sizeof(*s));
        s->kind = INPUT_FD;
        /* keep the shell's script fd away from user redirections; fd 0 is
         * special (exec < file must still affect the shell's input) */
        int use = fd;
        if (fd > 0) {
                use = fcntl(fd, F_DUPFD_CLOEXEC, 10);
                if (use < 0)
                        use = fd;
                else
                        s->u.fd.own = 1;
        }
        s->u.fd.fd = use;
        s->u.fd.seekable = lseek(use, 0, SEEK_CUR) >= 0;
        s->next = *stack;
        *stack = s;
}

void input_pop(input_source * nullable * nonnull stack)
{
        if (!*stack)
                return;
        input_source* nullable next = (*stack)->next;
        if ((*stack)->kind == INPUT_FD && (*stack)->u.fd.own)
                close((*stack)->u.fd.fd);
        free(*stack);
        *stack = next;
}

ssize_t input_getline_until(input_source * nullable * nonnull stack,
                            const input_source* nullable limit, strbuf* nonnull out)
{
        for (;;) {
                input_source* nullable s = *stack;
                if (!s || s == limit)
                        return -1;
                if (s->kind == INPUT_STRING) {
                        if (s->u.str.pos >= s->u.str.len) {
                                input_pop(stack);
                                continue;
                        }
                        size_t got = 0;
                        while (s->u.str.pos < s->u.str.len) {
                                char c = s->u.str.text[s->u.str.pos++];
                                sb_putc(out, c);
                                got++;
                                if (c == '\n')
                                        break;
                        }
                        return (ssize_t)got;
                }
                ssize_t n = fd_getline(s, out);
                if (n >= 0)
                        return n;
                input_pop(stack);
        }
}

ssize_t input_getchunk_until(input_source * nullable * nonnull stack,
                             const input_source* nullable limit, strbuf* nonnull out)
{
        for (;;) {
                input_source* nullable s = *stack;
                if (!s || s == limit)
                        return -1;
                if (s->kind == INPUT_FD && s->u.fd.fd != 0 && s->u.fd.seekable) {
                        /* private script fd: not synced back, invisible to
                         * children, so bulk-read whole lines in one append */
                        ssize_t n = fd_getchunk_lines(s, out);
                        if (n > 0)
                                return n;
                        input_pop(stack);
                        continue;
                }
                return input_getline_until(stack, limit, out);
        }
}

void input_sync(input_source* nullable stack)
{
        for (input_source* nullable s = stack; s; s = s->next) {
                if (s->kind != INPUT_FD || s->u.fd.pos >= s->u.fd.len)
                        continue;
                /* only fd 0 is visible to commands; script fds are private
                 * (dup'd >= 10, close-on-exec) and must keep their buffer */
                if (s->u.fd.fd != 0)
                        continue;
                if (!s->u.fd.seekable)
                        continue; /* cannot give bytes back: keep them buffered */
                if (lseek(s->u.fd.fd, -(off_t)(s->u.fd.len - s->u.fd.pos), SEEK_CUR) < 0) {
                        s->u.fd.seekable = 0; /* keep buffered bytes instead */
                        continue;
                }
                s->u.fd.pos = s->u.fd.len = 0;
        }
}
