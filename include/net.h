/*
 * net.h — thin helpers around the read()/write() system calls used to
 * talk to a TCP socket a line (or a terminated block of lines) at a
 * time. No library buffered I/O (fopen/fgets/...) is used anywhere:
 * everything goes through the raw system calls.
 */
#ifndef NET_H
#define NET_H

#include <signal.h>
#include <stddef.h>
#include <sys/types.h>

/* Set from a signal handler to make a recv_line() that is blocked in
 * read() give up (return -1) when the signal interrupts it, instead of
 * retrying. Used by the server's children for graceful shutdown. */
extern volatile sig_atomic_t net_shutdown_requested;

/* Set by recv_line() when a read failed because the socket's receive
 * timeout (SO_RCVTIMEO) expired, i.e. the client sat idle too long. */
extern int net_timed_out;

/* Write the whole buffer, looping over write() until every byte is
 * sent (a single write() is not guaranteed to send it all). */
ssize_t send_all(int fd, const char *buf, size_t len);

/* Send a NUL-terminated string as-is (no framing). */
int send_str(int fd, const char *str);

/* Send `text` followed by the MSG_END sentinel line, so the receiver
 * knows exactly where this logical message stops. */
int send_block(int fd, const char *text);

/* printf-style version of send_block(). */
int send_blockf(int fd, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/*
 * The client/server conversation is strict lock-step: every server
 * "turn" is exactly one text block followed by exactly one control
 * line telling the client what to do next:
 *   CTRL_INPUT — the server is about to recv_line() again, so the
 *                client should prompt the user and send one line back.
 *   CTRL_BYE   — the server is done with this client (or this login
 *                attempt) and will close the socket; the client should
 *                stop reading input and finish up.
 * send_prompt()/send_final() send a block followed by the matching
 * control line in one call so server.c never has to emit one without
 * the other.
 */
#define CTRL_INPUT "INPUT"
#define CTRL_BYE   "BYE"

int send_prompt(int fd, const char *text);
int send_promptf(int fd, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

int send_final(int fd, const char *text);
int send_finalf(int fd, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/* Read a single line from fd using read(), one byte at a time,
 * stopping at '\n' (which is discarded, as are '\r's so a telnet/nc
 * client also works). At most bufsize-1 bytes are stored; the rest of
 * an overlong line is read and discarded, so it can't leak into the
 * next read. Returns the number of bytes stored, or -1 on error, EOF
 * before any data, socket timeout, or shutdown (see above). */
int recv_line(int fd, char *buf, size_t bufsize);

/* Read lines with recv_line() and append them to buf until a line
 * equal to MSG_END is seen (that line itself is not included).
 * Returns the number of bytes stored in buf, or -1 on error/EOF
 * before a complete block was received. */
int recv_block(int fd, char *buf, size_t bufsize);

#endif /* NET_H */
