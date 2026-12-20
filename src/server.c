/*
 * server.c — process/socket/thread/shared-memory plumbing for the
 * banking server. All of the actual banking logic lives in bank.c and
 * the entity modules (customer.c, employee.c, manager.c, admin.c,
 * loan.c, feedback.c, transaction.c) — this file only wires together:
 *
 *   - socket()/bind()/listen()/accept() to take TCP connections.
 *   - fork() to create one child PROCESS per accepted client [Process
 *     Management]. The child runs bank_handle_client_connection() and
 *     exits; the parent immediately goes back to accept(). This has to
 *     be a process, not a thread: POSIX fcntl() record locks (used
 *     throughout store.c) are associated with a (process, inode) pair,
 *     not a thread, so two sessions sharing one process would never
 *     actually block each other.
 *   - bank_init() opens every data file exactly once, here, in the
 *     parent, before the accept loop starts — every forked child
 *     inherits the open fds instead of re-opening the files. (Locks
 *     taken by two children conflict either way: fcntl() locks belong
 *     to a process + file. Inherited fds share a file offset, which is
 *     why store.c only uses pread()/pwrite().)
 *   - session_table_create() sets up the mmap(MAP_SHARED|MAP_ANONYMOUS)
 *     + semaphore region (session.c) that enforces "one session per
 *     user" across every forked child [Semaphores + shared memory].
 *   - A pipe() created before the accept loop is inherited by every
 *     forked child. Children write one audit line per action into the
 *     write end (bank_log_audit); a dedicated pthread started once here
 *     reads the other end and appends to data/audit.log [Multithreading
 *     + Inter-Process Communication].
 *   - Graceful shutdown: on Ctrl+C the parent stops accepting, sends
 *     SIGTERM to every child it is tracking, and waits for them. A
 *     child's SIGTERM handler only sets a flag; the child finishes any
 *     operation in progress and exits at its next read from the client,
 *     so no read-modify-write is ever cut off half way. Stragglers get
 *     SIGKILL after a few seconds.
 */
#include "bank.h"
#include "common.h"
#include "net.h"
#include "session.h"
#include "util.h"
#include "wal.h"

#include <arpa/inet.h>
#include <sys/prctl.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;

/* Live children, so shutdown can signal exactly the processes this
 * server started. Written by the main loop only with SIGCHLD blocked,
 * and by the SIGCHLD handler — so the two never run at the same time. */
#ifndef MAX_CHILDREN /* override at build time with -DMAX_CHILDREN=<n> */
#define MAX_CHILDREN 1024
#endif
static pid_t g_children[MAX_CHILDREN];

static int has_free_slot(void)
{
    for (int i = 0; i < MAX_CHILDREN; i++)
        if (g_children[i] == 0)
            return 1;
    return 0;
}

static void track_child(pid_t pid)
{
    for (int i = 0; i < MAX_CHILDREN; i++)
        if (g_children[i] == 0) {
            g_children[i] = pid;
            return;
        }
}

/* SIGINT (Ctrl+C), SIGTERM (`kill`, `systemctl stop`) and SIGHUP
 * (terminal closed) all mean "shut down gracefully". */
static void sigint_handler(int sig)
{
    (void)sig;
    g_stop = 1;
}

/* Reap children as they finish so they never become zombies. */
static void sigchld_handler(int sig)
{
    (void)sig;
    int saved_errno = errno;
    pid_t pid;
    while ((pid = waitpid(-1, NULL, WNOHANG)) > 0)
        for (int i = 0; i < MAX_CHILDREN; i++)
            if (g_children[i] == pid)
                g_children[i] = 0;
    errno = saved_errno;
}

/* In a child: make the blocked read() in recv_line() give up. */
static void child_sigterm_handler(int sig)
{
    (void)sig;
    net_shutdown_requested = 1;
}

static int is_live_child(pid_t pid)
{
    for (int i = 0; i < MAX_CHILDREN; i++)
        if (g_children[i] == pid)
            return 1;
    return 0;
}

/* A journal file data/journal/<pid>.wal whose process is no longer one
 * of our live children belongs to a child that died (crashed, or was
 * kill -9'd) — possibly part way through an operation. Recover it now,
 * while the server keeps running (wal.h explains the safety checks).
 * Caller blocks SIGCHLD, so g_children can't change underneath us. */
static void recover_dead_children(BankCtx *ctx)
{
    DIR *d = opendir(WAL_DIR);
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        size_t n = strlen(e->d_name);
        if (n < 5 || strcmp(e->d_name + n - 4, ".wal") != 0)
            continue;
        pid_t pid = (pid_t)atoi(e->d_name);
        if (pid <= 0 || is_live_child(pid))
            continue;
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", WAL_DIR, e->d_name);
        bank_recover_journal(ctx, path);
    }
    closedir(d);
}

static int children_left(void)
{
    int n = 0;
    for (int i = 0; i < MAX_CHILDREN; i++)
        if (g_children[i] != 0)
            n++;
    return n;
}

static void stop_children(void)
{
    sigset_t chld, old;
    sigemptyset(&chld);
    sigaddset(&chld, SIGCHLD);

    sigprocmask(SIG_BLOCK, &chld, &old);
    int n = children_left();
    for (int i = 0; i < MAX_CHILDREN; i++)
        if (g_children[i] != 0)
            kill(g_children[i], SIGTERM);
    sigprocmask(SIG_SETMASK, &old, NULL);
    if (n > 0)
        printf("Waiting for %d client session(s) to finish...\n", n);

    /* Up to 5 s for children to finish what they're doing. */
    struct timespec tick = { 0, 100 * 1000 * 1000 };
    for (int waited = 0; waited < 50; waited++) {
        sigprocmask(SIG_BLOCK, &chld, &old);
        n = children_left();
        sigprocmask(SIG_SETMASK, &old, NULL);
        if (n == 0)
            return;
        nanosleep(&tick, NULL);
    }

    sigprocmask(SIG_BLOCK, &chld, &old);
    for (int i = 0; i < MAX_CHILDREN; i++)
        if (g_children[i] != 0)
            kill(g_children[i], SIGKILL);
    sigprocmask(SIG_SETMASK, &old, NULL);
    while (waitpid(-1, NULL, 0) > 0)
        ;
}

/* The one background thread in the server process: drains the read end
 * of the audit pipe and appends everything to AUDIT_LOG. Runs for the
 * whole lifetime of the server, started once in main(). */
static void *logger_thread_main(void *arg)
{
    int read_fd = *(int *)arg;
    int log_fd = open(AUDIT_LOG, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (log_fd < 0) {
        perror("logger: open(AUDIT_LOG)");
        return NULL;
    }

    char buf[BUF_SIZE];
    for (;;) {
        ssize_t n = read(read_fd, buf, sizeof(buf));
        if (n == 0)
            break; /* every writer (forked child) has closed its end */
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(log_fd, buf + off, (size_t)(n - off));
            if (w < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            off += w;
        }
    }
    close(log_fd);
    return NULL;
}

int main(int argc, char **argv)
{
    int port = SERVER_PORT;
    if (argc > 1)
        port = atoi(argv[1]);

    mkdir(DATA_DIR, 0755); /* ignore EEXIST; bank_init() reports real errors */

    /* Only one server may use this data at a time — including a server
     * that was killed but whose children are still finishing. Without
     * this, start-up crash recovery (which assumes nothing else is
     * running) could replay a live child's journal over newer data, and
     * a second session table would allow double logins. */
    int lock_fd = instance_lock(LOCK_FILE);
    if (lock_fd == -1) {
        fprintf(stderr,
                "Another server is already using %s/ (or sessions of a server that was killed are still\n"
                "finishing). Stop it first, or wait a few seconds and try again.\n", DATA_DIR);
        exit(EXIT_FAILURE);
    }
    if (lock_fd < 0)
        fprintf(stderr, "warning: could not lock %s (%s); not protected against a second server\n",
                LOCK_FILE, strerror(errno));
    pid_t server_pid = getpid();

    SessionTable *sessions = session_table_create();
    if (!sessions) {
        perror("session_table_create");
        exit(EXIT_FAILURE);
    }

    int log_pipe[2];
    if (pipe(log_pipe) < 0) {
        perror("pipe");
        exit(EXIT_FAILURE);
    }

    /* The logger thread must never receive the server's signals. A
     * signal sent to the process (Ctrl+C, `kill`, SIGCHLD) is delivered
     * to ANY thread that doesn't block it; if the logger thread got it,
     * the main thread would stay asleep in accept() and not notice the
     * shutdown request (or a dead child) until the next connection.
     * A new thread inherits the creating thread's signal mask, so block
     * them while creating it, then unblock them in the main thread. */
    sigset_t srv_sigs, prev_mask;
    sigemptyset(&srv_sigs);
    sigaddset(&srv_sigs, SIGINT);
    sigaddset(&srv_sigs, SIGTERM);
    sigaddset(&srv_sigs, SIGHUP);
    sigaddset(&srv_sigs, SIGCHLD);
    pthread_sigmask(SIG_BLOCK, &srv_sigs, &prev_mask);
    pthread_t logger_tid;
    if (pthread_create(&logger_tid, NULL, logger_thread_main, &log_pipe[0]) != 0) {
        perror("pthread_create");
        exit(EXIT_FAILURE);
    }
    pthread_sigmask(SIG_SETMASK, &prev_mask, NULL);

    BankCtx ctx;
    int brc = bank_init(&ctx, sessions, log_pipe[1]);
    if (brc == -1) {
        perror("bank_init");
        exit(EXIT_FAILURE);
    }
    if (brc == -2)
        exit(EXIT_FAILURE); /* bank_init() already explained what to do */

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sigint_handler;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sigchld_handler;
    sigaction(SIGCHLD, &sa, NULL); /* no SA_RESTART: accept() should return EINTR */

    signal(SIGPIPE, SIG_IGN); /* a client that vanishes mid-write() shouldn't kill us */

    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("socket");
        exit(EXIT_FAILURE);
    }

    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)port);

    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        exit(EXIT_FAILURE);
    }
    if (listen(listen_fd, BACKLOG) < 0) {
        perror("listen");
        exit(EXIT_FAILURE);
    }

    printf("forkBank server listening on port %d (pid %d)\n", port, getpid());
    printf("Press Ctrl+C to stop.\n");
    fflush(stdout);

    while (!g_stop) {
        struct sockaddr_in cli_addr;
        socklen_t cli_len = sizeof(cli_addr);
        int conn_fd = accept(listen_fd, (struct sockaddr *)&cli_addr, &cli_len);
        if (conn_fd < 0) {
            if (errno == EINTR) {
                /* Usually SIGCHLD: a child ended. If it died mid-way,
                 * its journal is waiting for us. */
                sigset_t blk, prev;
                sigemptyset(&blk);
                sigaddset(&blk, SIGCHLD);
                sigprocmask(SIG_BLOCK, &blk, &prev);
                recover_dead_children(&ctx);
                sigprocmask(SIG_SETMASK, &prev, NULL);
                continue; /* loop condition re-checks g_stop */
            }
            perror("accept");
            continue;
        }

        /* SIGCHLD stays blocked from fork() until the child is in
         * g_children, so a child that exits instantly can't be reaped
         * before it was ever tracked. */
        sigset_t chld, old;
        sigemptyset(&chld);
        sigaddset(&chld, SIGCHLD);
        sigprocmask(SIG_BLOCK, &chld, &old);
        recover_dead_children(&ctx); /* before any new child can reuse a pid */

        /* A child that isn't in g_children is invisible to everything that
         * depends on it: shutdown wouldn't signal it, and its journal would
         * look like a dead child's and be "recovered" (deleted) under its
         * feet. So with no free slot, don't fork: first let a pending
         * SIGCHLD reap finished children, then turn the client away. */
        if (!has_free_slot()) {
            sigprocmask(SIG_SETMASK, &old, NULL); /* delivers a pending SIGCHLD */
            sigprocmask(SIG_BLOCK, &chld, NULL);
            recover_dead_children(&ctx);
        }
        if (!has_free_slot()) {
            sigprocmask(SIG_SETMASK, &old, NULL);
            send_final(conn_fd, "The server is busy (too many clients). Please try again later.\n");
            close(conn_fd);
            continue;
        }

        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            sigprocmask(SIG_SETMASK, &old, NULL);
            close(conn_fd);
            continue;
        }
        if (pid == 0) {
            /* Child process: services exactly this one client, using
             * the BankCtx (data-file fds) and SessionTable (mmap'd
             * region) it inherited from the parent at fork() time. */
            sigprocmask(SIG_SETMASK, &old, NULL);
            signal(SIGCHLD, SIG_DFL);
            signal(SIGINT, SIG_IGN); /* Ctrl+C / hang-up reach the whole process */
            signal(SIGHUP, SIG_IGN); /* group; the parent decides, then sends SIGTERM */
            memset(&sa, 0, sizeof(sa));
            sa.sa_handler = child_sigterm_handler; /* no SA_RESTART: interrupt read() */
            sigaction(SIGTERM, &sa, NULL);

            /* If the parent dies without a graceful shutdown (kill -9, a
             * crash), the kernel sends us SIGTERM: finish the current
             * operation, tell the client, exit — no orphans left serving
             * clients with no audit log and no crash recovery behind them.
             * (Linux-specific.) The getppid() check covers a parent that
             * died before prctl() ran: we'd have been re-parented already. */
            prctl(PR_SET_PDEATHSIG, SIGTERM);
            if (getppid() != server_pid)
                net_shutdown_requested = 1;

            close(listen_fd);
            close(log_pipe[0]);
            bank_handle_client_connection(&ctx, conn_fd);
            wal_close(); /* its journal is empty: remove it */
            close(conn_fd);
            close(log_pipe[1]);
            _exit(EXIT_SUCCESS);
        }
        /* Parent: this connection belongs to the child now. */
        track_child(pid);
        sigprocmask(SIG_SETMASK, &old, NULL);
        close(conn_fd);
    }

    printf("\nShutting down...\n");
    close(listen_fd);
    stop_children();
    recover_dead_children(&ctx); /* any child we had to SIGKILL */
    bank_close(&ctx);

    /* Closing our copy of the write end is what lets the logger
     * thread's read() finally see EOF and return. */
    close(log_pipe[1]);
    close(log_pipe[0]);
    pthread_join(logger_tid, NULL);

    session_table_destroy(sessions);

    printf("Server stopped.\n");
    return 0;
}
