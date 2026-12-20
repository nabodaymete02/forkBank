/*
 * bank.h — the Bank class from the design: owns every open data file,
 * the audit-log pipe, and the shared session table, and is the single
 * entry point a forked child calls with its freshly-accept()ed client
 * socket. Everything downstream (login, per-role menus, the actual
 * banking operations) is reached only through here.
 */
#ifndef BANK_H
#define BANK_H

#include "common.h"
#include "session.h"
#include "store.h"

typedef struct {
    Table customers;
    Table employees;
    Table managers;
    Table admins;
    Table loans;
    Table feedback;
    Table transactions;
    SessionTable *sessions;
    int   log_fd;              /* write end of the pipe to the logger thread */
} BankCtx;

/* Opens every data file (creating it if missing) and checks it has the
 * record layout this build expects. Called once, by the parent, before
 * the accept()/fork() loop, so every forked child simply inherits the
 * open file descriptors instead of re-opening seven files per client.
 * (fcntl() locks would conflict between children either way — they
 * belong to a process + file, not to a descriptor. Because inherited
 * descriptors share one file offset, all record I/O uses pread()/
 * pwrite() with explicit offsets, never lseek()+read().) Returns 0 on success, -1 on an open error, -2 if a data file was
 * written by an older build with a different record layout.
 *
 * Also recovers from a crash: re-applies every operation still in the
 * write-ahead log (wal.h), then makes loans and employees' assigned
 * lists agree again. */
int bank_init(BankCtx *ctx, SessionTable *sessions, int log_fd);
void bank_close(BankCtx *ctx);

/* All seven tables, for the write-ahead log's recovery (wal.h). */
#define BANK_NTABLES 7
void bank_tables(BankCtx *ctx, Table *out[BANK_NTABLES]);

/* Called by the parent when a child process has died with this journal
 * file left behind: re-applies the committed changes that are still
 * safe to apply (see wal.h) and deletes the file. */
int bank_recover_journal(BankCtx *ctx, const char *path);

/* Appends one timestamped line to data/audit.log via the logger
 * thread's pipe (printf-style). A single write() under PIPE_BUF is
 * atomic, so concurrent children can never interleave a line. */
void bank_log_audit(BankCtx *ctx, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/* Run entirely inside the forked child. Drives role selection, login,
 * and the per-role menu until the client logs out for good,
 * disconnects or idles out. Always leaves the session table exactly as
 * it found it (any session this connection opened is closed again
 * before returning, however it returns). */
void bank_handle_client_connection(BankCtx *ctx, int client_fd);

#endif /* BANK_H */
