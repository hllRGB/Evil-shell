// vim: set sw=8 ts=8 et:
#include "input.h"

#include <errno.h>
#include <unistd.h>

static int fd_fill(input_source* nonnull s);
static ssize_t fd_getline(input_source* nonnull s, strbuf* nonnull out);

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
                         * children, so hand the whole buffered block to the
                         * parser in one append instead of one line at a time */
                        if (s->u.fd.pos == s->u.fd.len && !fd_fill(s)) {
                                input_pop(stack);
                                continue;
                        }
                        size_t n = s->u.fd.len - s->u.fd.pos;
                        sb_putn(out, s->u.fd.buf + s->u.fd.pos, n);
                        s->u.fd.pos = s->u.fd.len;
                        return (ssize_t)n;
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
