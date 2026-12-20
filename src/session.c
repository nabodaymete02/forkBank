#include "session.h"

#include <errno.h>
#include <signal.h>
#include <stddef.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

SessionTable *session_table_create(void)
{
    void *mem = mmap(NULL, sizeof(SessionTable), PROT_READ | PROT_WRITE,
                     MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED)
        return NULL;

    SessionTable *st = (SessionTable *)mem;
    memset(st, 0, sizeof(*st));

    /* pshared = 1: this semaphore is shared between processes (every
     * fork()ed child), not just threads of one process. */
    if (sem_init(&st->mutex, 1, 1) != 0) {
        munmap(mem, sizeof(SessionTable));
        return NULL;
    }
    return st;
}

void session_table_destroy(SessionTable *st)
{
    if (!st)
        return;
    sem_destroy(&st->mutex);
    munmap(st, sizeof(SessionTable));
}

/* sem_wait() can be interrupted by a signal (e.g. SIGCHLD/SIGTERM);
 * retry so we never touch the table without holding the semaphore. */
static void lock_table(SessionTable *st)
{
    while (sem_wait(&st->mutex) != 0 && errno == EINTR)
        ;
}

static void unlock_table(SessionTable *st)
{
    sem_post(&st->mutex);
}

/* kill(pid, 0) sends no signal; it only checks the process exists. */
static int process_alive(pid_t pid)
{
    return kill(pid, 0) == 0 || errno != ESRCH;
}

int session_login(SessionTable *st, int role, int user_id)
{
    lock_table(st);

    int free_slot = -1;
    for (int i = 0; i < MAX_SESSIONS; i++) {
        SessionSlot *s = &st->slots[i];
        if (s->in_use && !process_alive(s->pid)) {
            s->in_use = 0; /* owner died without logging out: reclaim */
            st->count--;
        }
        if (!s->in_use) {
            if (free_slot < 0)
                free_slot = i;
            continue;
        }
        if (s->role == role && s->user_id == user_id) {
            unlock_table(st);
            return -1; /* already logged in elsewhere */
        }
    }
    if (free_slot < 0) {
        unlock_table(st);
        return -2; /* table full */
    }

    st->slots[free_slot] = (SessionSlot){ 1, role, user_id, getpid() };
    st->count++;

    unlock_table(st);
    return 0;
}

void session_logout(SessionTable *st, int role, int user_id)
{
    lock_table(st);

    pid_t me = getpid();
    for (int i = 0; i < MAX_SESSIONS; i++) {
        SessionSlot *s = &st->slots[i];
        if (s->in_use && s->role == role && s->user_id == user_id && s->pid == me) {
            s->in_use = 0;
            st->count--;
            break;
        }
    }

    unlock_table(st);
}

/* ------------------------------------------------------------------ */
/* failed-login tracking (caller holds the semaphore)                  */
/* ------------------------------------------------------------------ */

static LoginRecord *find_login(SessionTable *st, int role, int user_id, int create)
{
    /* While searching, also pick where a new record would go. In order of
     * preference: an empty record; the oldest record that is not currently
     * locking an account out; and only if every record is an active
     * lockout (it takes three failures on each of 256 different accounts
     * within a minute), the lockout that ends soonest. Never evicting an active
     * lockout while there is a choice means failing on made-up ids cannot
     * be used to wash a real account's lockout away. */
    time_t now = time(NULL);
    LoginRecord *empty = NULL, *oldest = NULL, *soonest = NULL;
    for (int i = 0; i < MAX_LOGIN_TRACK; i++) {
        LoginRecord *r = &st->logins[i];
        if (r->failures > 0 && r->role == role && r->user_id == user_id)
            return r;
        if (r->failures == 0) {
            if (!empty)
                empty = r;
        } else if (r->locked_until > now) {
            if (!soonest || r->locked_until < soonest->locked_until)
                soonest = r;
        } else if (!oldest || r->last_failure < oldest->last_failure) {
            oldest = r;
        }
    }
    if (!create)
        return NULL;
    LoginRecord *victim = empty ? empty : oldest ? oldest : soonest;
    *victim = (LoginRecord){ role, user_id, 0, 0, 0 };
    return victim;
}

int session_login_locked(SessionTable *st, int role, int user_id)
{
    lock_table(st);
    int remaining = 0;
    LoginRecord *r = find_login(st, role, user_id, 0);
    if (r) {
        time_t now = time(NULL);
        if (r->locked_until > now)
            remaining = (int)(r->locked_until - now);
        else if (r->locked_until != 0)
            *r = (LoginRecord){ 0 }; /* lock expired: fresh start */
    }
    unlock_table(st);
    return remaining;
}

void session_login_failed(SessionTable *st, int role, int user_id)
{
    lock_table(st);
    LoginRecord *r = find_login(st, role, user_id, 1);
    r->failures++;
    r->last_failure = time(NULL);
    if (r->failures >= LOGIN_MAX_ATTEMPTS)
        r->locked_until = r->last_failure + LOGIN_LOCK_SECONDS;
    unlock_table(st);
}

void session_login_succeeded(SessionTable *st, int role, int user_id)
{
    lock_table(st);
    LoginRecord *r = find_login(st, role, user_id, 0);
    if (r)
        *r = (LoginRecord){ 0 };
    unlock_table(st);
}
