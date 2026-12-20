/*
 * client.c — the banking client.
 *
 * The client is deliberately thin: it never needs to know the exact
 * menu structure the server implements. Every server "turn" is one
 * text block (see net.h) followed by one control line:
 *   CTRL_INPUT -> print the block, prompt the user, send one line back.
 *   CTRL_BYE   -> print the block, the server is closing; stop.
 * That symmetry is what keeps this file so short.
 *
 * Socket I/O and even reading the user's own typed line both go
 * through recv_line()/send_str() (net.c), which are built directly on
 * the read()/write() system calls rather than library buffered I/O.
 *
 * Password prompts: when the server's prompt ends in "password: " and
 * stdin is a terminal, echo is switched off with tcsetattr() while the
 * user types, so the password never appears on screen. A SIGINT/SIGTERM
 * handler restores the terminal if the user quits mid-password.
 */
#include "common.h"
#include "net.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>

static struct termios g_saved_tty;
static volatile sig_atomic_t g_echo_off = 0;

static void restore_echo(void)
{
    if (g_echo_off) {
        tcsetattr(STDIN_FILENO, TCSANOW, &g_saved_tty);
        g_echo_off = 0;
    }
}

static void quit_handler(int sig)
{
    if (g_echo_off)
        tcsetattr(STDIN_FILENO, TCSANOW, &g_saved_tty);
    signal(sig, SIG_DFL);
    raise(sig);
}

static void hide_echo(void)
{
    if (!isatty(STDIN_FILENO) || tcgetattr(STDIN_FILENO, &g_saved_tty) != 0)
        return;
    struct termios t = g_saved_tty;
    t.c_lflag &= ~(tcflag_t)ECHO;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &t) == 0)
        g_echo_off = 1;
}

/* Does the prompt block end with "password: " (any case)? */
static int asks_for_password(const char *block)
{
    static const char tail[] = "password: ";
    size_t len = strlen(block), tl = sizeof(tail) - 1;
    while (len > 0 && block[len - 1] == '\n')
        len--; /* recv_block() leaves a trailing newline */
    if (len < tl)
        return 0;
    for (size_t i = 0; i < tl; i++)
        if (tolower((unsigned char)block[len - tl + i]) != tail[i])
            return 0;
    return 1;
}

int main(int argc, char **argv)
{
    const char *ip = (argc > 1) ? argv[1] : "127.0.0.1";
    int port = (argc > 2) ? atoi(argv[2]) : SERVER_PORT;

    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        perror("socket");
        return EXIT_FAILURE;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1) {
        fprintf(stderr, "Invalid server address: %s\n", ip);
        close(sock);
        return EXIT_FAILURE;
    }

    if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("connect");
        close(sock);
        return EXIT_FAILURE;
    }

    printf("Connected to banking server at %s:%d\n\n", ip, port);

    signal(SIGINT, quit_handler);
    signal(SIGTERM, quit_handler);

    char block[BUF_SIZE];
    char ctrl[LINE_SIZE];
    char input[LINE_SIZE];

    for (;;) {
        if (recv_block(sock, block, sizeof(block)) < 0) {
            printf("\n[Connection closed by server]\n");
            break;
        }
        printf("%s\n", block);

        if (recv_line(sock, ctrl, sizeof(ctrl)) < 0) {
            printf("\n[Connection closed by server]\n");
            break;
        }

        if (strcmp(ctrl, CTRL_BYE) == 0)
            break; /* server is closing; nothing more to send */

        printf("> ");
        fflush(stdout);

        int secret = asks_for_password(block);
        if (secret)
            hide_echo(); /* before waiting, so not one keystroke is echoed */

        /* Wait for the user's input *or* the server: if the server
         * closes the session while we wait (idle timeout, shutdown),
         * show its message now instead of after the next Enter. */
        struct pollfd pfd[2] = { { STDIN_FILENO, POLLIN, 0 }, { sock, POLLIN, 0 } };
        while (poll(pfd, 2, -1) < 0 && errno == EINTR)
            ;
        if (!(pfd[0].revents & (POLLIN | POLLHUP)) && pfd[1].revents) {
            restore_echo();
            printf("\n");
            if (recv_block(sock, block, sizeof(block)) >= 0)
                printf("%s\n", block);
            else
                printf("[Connection closed by server]\n");
            break;
        }

        int n = recv_line(STDIN_FILENO, input, sizeof(input));
        if (secret && g_echo_off) {
            restore_echo();
            printf("\n"); /* the user's Enter wasn't echoed either */
        }
        if (n < 0) {
            printf("\n[Input closed, disconnecting]\n");
            break;
        }

        char line[LINE_SIZE + 1];
        snprintf(line, sizeof(line), "%s\n", input);
        if (send_str(sock, line) < 0) {
            printf("\n[Failed to reach server]\n");
            break;
        }
    }

    close(sock);
    printf("Disconnected.\n");
    return 0;
}
