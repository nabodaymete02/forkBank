#include "net.h"
#include "common.h"

#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

ssize_t send_all(int fd, const char *buf, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, buf + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        sent += (size_t)n;
    }
    return (ssize_t)sent;
}

int send_str(int fd, const char *str)
{
    return send_all(fd, str, strlen(str)) < 0 ? -1 : 0;
}

int send_block(int fd, const char *text)
{
    if (send_str(fd, text) < 0)
        return -1;
    /* Make sure the block ends on its own line before the sentinel. */
    size_t len = strlen(text);
    if (len == 0 || text[len - 1] != '\n') {
        if (send_str(fd, "\n") < 0)
            return -1;
    }
    return send_str(fd, MSG_END "\n");
}

int send_blockf(int fd, const char *fmt, ...)
{
    char buf[BUF_SIZE];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return send_block(fd, buf);
}

int send_prompt(int fd, const char *text)
{
    if (send_block(fd, text) < 0)
        return -1;
    return send_str(fd, CTRL_INPUT "\n");
}

int send_promptf(int fd, const char *fmt, ...)
{
    char buf[BUF_SIZE];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return send_prompt(fd, buf);
}

int send_final(int fd, const char *text)
{
    if (send_block(fd, text) < 0)
        return -1;
    return send_str(fd, CTRL_BYE "\n");
}

int send_finalf(int fd, const char *fmt, ...)
{
    char buf[BUF_SIZE];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return send_final(fd, buf);
}

volatile sig_atomic_t net_shutdown_requested = 0;
int net_timed_out = 0;

int recv_line(int fd, char *buf, size_t bufsize)
{
    size_t i = 0;
    char c;
    int saw_eof = 0;

    if (bufsize == 0)
        return -1;

    for (;;) {
        if (net_shutdown_requested)
            return -1;
        ssize_t n = read(fd, &c, 1);
        if (n == 0) {
            /* Clean EOF: the peer closed the connection. This is
             * distinct from a blank line, which arrives as a lone
             * '\n' byte (n == 1) and is handled below. */
            saw_eof = 1;
            break;
        }
        if (n < 0) {
            if (errno == EINTR && !net_shutdown_requested)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                net_timed_out = 1; /* SO_RCVTIMEO expired */
            return -1;
        }
        if (c == '\n')
            break;
        /* Past the buffer: keep reading but discard, so the rest of an
         * overlong line can't be mistaken for the answer to the next
         * prompt. The caller sees the line truncated to bufsize-1. */
        if (c != '\r' && i < bufsize - 1)
            buf[i++] = c;
    }
    buf[i] = '\0';
    if (saw_eof && i == 0)
        return -1;
    return (int)i;
}

int recv_block(int fd, char *buf, size_t bufsize)
{
    size_t used = 0;
    char line[1024]; /* server lines are short, but don't truncate long ones */

    buf[0] = '\0';
    for (;;) {
        int n = recv_line(fd, line, sizeof(line));
        if (n < 0)
            return -1;
        if (strcmp(line, MSG_END) == 0)
            return (int)used;

        size_t linelen = strlen(line);
        if (used + linelen + 1 >= bufsize)
            return -1; /* block too large for caller's buffer */

        memcpy(buf + used, line, linelen);
        used += linelen;
        buf[used++] = '\n';
        buf[used] = '\0';
    }
}
