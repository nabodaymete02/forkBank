/*
 * session.h — enforces "one active session per user" (per role+id)
 * across every forked client-handler process, and tracks failed logins
 * per account so the attempt limit can't be bypassed by reconnecting.
 *
 * A plain in-memory table would not work here: main() fork()s a brand
 * new process per connection, so each has its own private address
 * space. Instead, the table lives in a single mmap(MAP_SHARED |
 * MAP_ANONYMOUS) region created once by the parent *before* the first
 * fork() — MAP_SHARED anonymous pages are the one kind of "heap" memory
 * that stays the same physical memory in every process that inherits
 * them via fork(), rather than being copy-on-write private. Access is
 * serialized with a POSIX semaphore embedded in that same region
 * (sem_init(..., pshared=1)), which is this project's required
 * semaphore usage — an inter-process mutex that a pthread_mutex_t
 * cannot be used for across separate processes.
 */
#ifndef SESSION_H
#define SESSION_H

#include "common.h"

#include <semaphore.h>
#include <sys/types.h>
#include <time.h>

typedef struct {
    int   in_use;
    int   role;
    int   user_id;
    pid_t pid;
} SessionSlot;

typedef struct {
    int    role;
    int    user_id;
    int    failures;      /* consecutive failed attempts */
    time_t last_failure;
    time_t locked_until;  /* 0 = not locked */
} LoginRecord;

typedef struct {
    sem_t       mutex;
    int         count;
    SessionSlot slots[MAX_SESSIONS];
    LoginRecord logins[MAX_LOGIN_TRACK];
} SessionTable;

/* Create the shared mapping and initialize the embedded semaphore.
 * Must be called exactly once, by the parent, before the first
 * fork(). Returns NULL on error. */
SessionTable *session_table_create(void);

/* Undo session_table_create(). Only the process shutting the whole
 * server down should call this. */
void session_table_destroy(SessionTable *st);

/* Register (role, user_id) as logged in by the calling process. Returns
 * 0 on success, -1 if that user already has an active session
 * elsewhere, -2 if the session table is full.
 *
 * A slot whose owning process no longer exists (it was SIGKILLed or
 * crashed before it could log out) is reclaimed automatically, so a
 * dead session never locks its user out until a server restart. */
int session_login(SessionTable *st, int role, int user_id);

/* Release the (role, user_id) slot owned by the calling process. Safe
 * to call even if no matching slot exists. */
void session_logout(SessionTable *st, int role, int user_id);

/* Per-account brute-force protection. session_login_locked() returns
 * the seconds remaining if the account is currently locked, else 0.
 * session_login_failed() records a failure and locks the account for
 * LOGIN_LOCK_SECONDS once LOGIN_MAX_ATTEMPTS is reached;
 * session_login_succeeded() clears the record. Records are kept for any
 * (role, id) — existing or not — so lockout replies don't reveal which
 * ids exist. */
int  session_login_locked(SessionTable *st, int role, int user_id);
void session_login_failed(SessionTable *st, int role, int user_id);
void session_login_succeeded(SessionTable *st, int role, int user_id);

#endif /* SESSION_H */
