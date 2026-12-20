/*
 * bank.c — data-file setup, the audit log, role selection and login,
 * and the per-connection loop. The four role menus live in
 * menu_customer.c / menu_employee.c / menu_manager.c / menu_admin.c,
 * built on the shared helpers in bank_ui.c.
 */
#include "bank.h"

#include "admin.h"
#include "bank_ui.h"
#include "customer.h"
#include "employee.h"
#include "manager.h"
#include "net.h"
#include "util.h"
#include "wal.h"

#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* setup / teardown / audit log                                        */
/* ------------------------------------------------------------------ */

static void report_unrecovered(const char *table, int id, void *arg)
{
    BankCtx *ctx = arg;
    fprintf(stderr, "recovery: %s record #%d was changed after the crash; left as is\n", table, id);
    bank_log_audit(ctx, "RECOVERY_SKIPPED table=%s id=%d", table, id);
}

void bank_tables(BankCtx *ctx, Table *out[BANK_NTABLES])
{
    Table *all[BANK_NTABLES] = { &ctx->customers, &ctx->employees, &ctx->managers, &ctx->admins,
                                 &ctx->loans, &ctx->feedback, &ctx->transactions };
    memcpy(out, all, sizeof(all));
}

int bank_recover_journal(BankCtx *ctx, const char *path)
{
    Table *tables[BANK_NTABLES];
    bank_tables(ctx, tables);
    int n = wal_recover_file(path, tables, BANK_NTABLES, 1, report_unrecovered, ctx);
    if (n > 0)
        bank_log_audit(ctx, "RECOVERY journal=%s changes_applied=%d", path, n);
    return n;
}

/* Loans and employees' assigned_loans lists describe the same link from
 * two sides, and a few multi-step admin actions (assigning a loan,
 * deleting/promoting an employee) update them in separate steps. After
 * a crash this makes them agree again, treating loans.dat as the truth:
 *   - an "assigned" loan whose employee is gone or inactive goes back
 *     to "pending";
 *   - each active employee's list is rebuilt from the loans assigned
 *     to them.
 * Runs at server start, before any client can connect. */
static void reconcile_loans(BankCtx *ctx)
{
    int returned = 0, rebuilt = 0;
    off_t cursor = 0;
    Loan l;
    while (table_scan(&ctx->loans, &cursor, &l) == 1) {
        if (strcmp(l.status, LOAN_ASSIGNED) != 0)
            continue;
        Employee e;
        if (employee_find(&ctx->employees, l.assigned_employee_id, &e, NULL) != 0 ||
            strcmp(e.status, STATUS_ACTIVE) != 0) {
            if (loan_unassign(&ctx->loans, l.loan_id, l.assigned_employee_id) == 0)
                returned++;
        }
    }

    cursor = 0;
    Employee e;
    while (table_scan(&ctx->employees, &cursor, &e) == 1) {
        Employee want = e;
        want.loan_count = 0;
        memset(want.assigned_loans, 0, sizeof(want.assigned_loans));
        off_t lc = 0;
        while (table_scan(&ctx->loans, &lc, &l) == 1) {
            if (l.assigned_employee_id != e.employee_id || strcmp(l.status, LOAN_ASSIGNED) != 0)
                continue;
            if (want.loan_count < MAX_ASSIGNED_LOANS)
                want.assigned_loans[want.loan_count++] = l.loan_id;
            else if (loan_unassign(&ctx->loans, l.loan_id, e.employee_id) == 0)
                returned++; /* over the limit: back to the queue */
        }
        if (memcmp(&want, &e, sizeof(e)) != 0 && table_put(&ctx->employees, &want) == 0)
            rebuilt++;
    }

    if (returned || rebuilt) {
        fprintf(stderr, "Startup check: %d loan(s) returned to pending, %d employee list(s) corrected.\n",
                returned, rebuilt);
        bank_log_audit(ctx, "RECONCILE loans_returned=%d employee_lists_fixed=%d", returned, rebuilt);
    }
}

int bank_init(BankCtx *ctx, SessionTable *sessions, int log_fd)
{
    ctx->sessions = sessions;
    ctx->log_fd = log_fd;

    struct { Table *t; const char *path; size_t size, id_off; } files[] = {
        { &ctx->customers,    CUSTOMER_FILE,    sizeof(Customer),    offsetof(Customer, user_id) },
        { &ctx->employees,    EMPLOYEE_FILE,    sizeof(Employee),    offsetof(Employee, employee_id) },
        { &ctx->managers,     MANAGER_FILE,     sizeof(Manager),     offsetof(Manager, manager_id) },
        { &ctx->admins,       ADMIN_FILE,       sizeof(Admin),       offsetof(Admin, admin_id) },
        { &ctx->loans,        LOAN_FILE,        sizeof(Loan),        offsetof(Loan, loan_id) },
        { &ctx->feedback,     FEEDBACK_FILE,    sizeof(Feedback),    offsetof(Feedback, feedback_id) },
        { &ctx->transactions, TRANSACTION_FILE, sizeof(Transaction), offsetof(Transaction, transaction_id) },
    };
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        if (table_open(files[i].t, files[i].path, files[i].size, files[i].id_off) < 0)
            return -1;
        if (table_check_layout(files[i].t) != 0) {
            fprintf(stderr, "%s was written by an older version (record size differs).\n"
                            "Reset the data with: make init FORCE=1\n", files[i].path);
            return -2;
        }
    }

    /* Finish any operation that was journaled but cut off by a crash
     * (see wal.h), then make the loan <-> employee links agree. */
    Table *tables[BANK_NTABLES];
    bank_tables(ctx, tables);
    int recovered = wal_recover_all(tables, BANK_NTABLES, report_unrecovered, ctx);
    if (recovered > 0) {
        fprintf(stderr, "Recovered %d interrupted operation(s) from the journal.\n", recovered);
        bank_log_audit(ctx, "RECOVERY interrupted_operations=%d", recovered);
    }
    reconcile_loans(ctx);
    return 0;
}

void bank_close(BankCtx *ctx)
{
    table_close(&ctx->customers);
    table_close(&ctx->employees);
    table_close(&ctx->managers);
    table_close(&ctx->admins);
    table_close(&ctx->loans);
    table_close(&ctx->feedback);
    table_close(&ctx->transactions);
}

void bank_log_audit(BankCtx *ctx, const char *fmt, ...)
{
    char msg[LINE_SIZE];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    time_t now = time(NULL);
    struct tm tm_buf;
    localtime_r(&now, &tm_buf);
    char ts[TS_LEN];
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm_buf);

    char line[LINE_SIZE + TS_LEN + 8];
    int n = snprintf(line, sizeof(line), "[%s] %s\n", ts, msg);
    if (n <= 0)
        return;

    /* One write() under PIPE_BUF (>= 512 bytes on every POSIX system;
     * this line is under 300) is atomic, so lines from concurrent
     * forked children can never interleave, without extra locking. */
    size_t len = (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(ctx->log_fd, line + off, len - off);
        if (w < 0) {
            if (errno == EINTR)
                continue; /* SIGCHLD/SIGTERM arrived: just try again */
            break;
        }
        off += (size_t)w;
    }
}

/* ------------------------------------------------------------------ */
/* role selection + login                                              */
/* ------------------------------------------------------------------ */

static const char *ROLE_MENU =
    "==== forkBank Banking Server ====\n"
    "Select your role:\n"
    "  1) Customer\n"
    "  2) Bank Employee\n"
    "  3) Manager\n"
    "  4) Administrator\n"
    "Enter choice: ";

static int select_role(int fd, const char *banner)
{
    char prompt[BUF_SIZE];
    snprintf(prompt, sizeof(prompt), "%s%s", banner, ROLE_MENU);
    for (;;) {
        int role;
        int rc = ask_int_range(fd, prompt, ROLE_CUSTOMER, ROLE_ADMIN, &role);
        if (rc < 0)
            return -1;
        if (rc == 0)
            return role;
        snprintf(prompt, sizeof(prompt), "Invalid choice.\n\n%s", ROLE_MENU);
    }
}

typedef enum { LOGIN_OK, LOGIN_BAD, LOGIN_INACTIVE } LoginResult;

/* Fetches the stored hash (and active flag) for (role, id). Returns 0
 * if the account exists. */
static int lookup_account(BankCtx *ctx, int role, int id, char hash[HASH_LEN], int *active)
{
    *active = 1;
    switch (role) {
    case ROLE_CUSTOMER: {
        Customer c;
        if (customer_find(&ctx->customers, id, &c, NULL) != 0) return -1;
        memcpy(hash, c.password, HASH_LEN);
        *active = strcmp(c.status, STATUS_ACTIVE) == 0;
        return 0;
    }
    case ROLE_EMPLOYEE: {
        Employee e;
        if (employee_find(&ctx->employees, id, &e, NULL) != 0) return -1;
        memcpy(hash, e.password, HASH_LEN);
        *active = strcmp(e.status, STATUS_ACTIVE) == 0;
        return 0;
    }
    case ROLE_MANAGER: {
        Manager m;
        if (manager_find(&ctx->managers, id, &m, NULL) != 0) return -1;
        memcpy(hash, m.password, HASH_LEN);
        return 0;
    }
    default: {
        Admin a;
        if (admin_find(&ctx->admins, id, &a, NULL) != 0) return -1;
        memcpy(hash, a.password, HASH_LEN);
        return 0;
    }
    }
}

static LoginResult check_credentials(BankCtx *ctx, int role, int id, const char *pw)
{
    char hash[HASH_LEN];
    int active;
    if (lookup_account(ctx, role, id, hash, &active) != 0) {
        /* Same work as a real check, so timing doesn't reveal which
         * ids exist. */
        password_dummy_verify(pw);
        return LOGIN_BAD;
    }
    if (!password_verify(pw, hash))
        return LOGIN_BAD;
    /* Only reveal "deactivated" to someone who knows the password. */
    return active ? LOGIN_OK : LOGIN_INACTIVE;
}

/* Up to LOGIN_MAX_ATTEMPTS tries on this connection; failures are also
 * counted per account across *all* connections (session.c), and an
 * account that reaches the limit is locked for LOGIN_LOCK_SECONDS even
 * if the attacker reconnects. Registers the session on success. */
static int do_login(BankCtx *ctx, int fd, int role, int *out_id)
{
    const char *id_prompt = "Enter your ID: ";
    char idline[LINE_SIZE], pwline[LINE_SIZE];

    for (int attempt = 1; attempt <= LOGIN_MAX_ATTEMPTS; attempt++) {
        if (ask_line(fd, id_prompt, idline, sizeof(idline)) < 0) return -1;
        if (ask_line(fd, "Enter your password: ", pwline, sizeof(pwline)) < 0) return -1;

        int id;
        if (parse_id(idline, &id) != 0)
            id = 0; /* never a real account: counts as a failed attempt */

        int locked_for = id ? session_login_locked(ctx->sessions, role, id) : 0;
        if (locked_for > 0) {
            bank_log_audit(ctx, "LOGIN_LOCKED role=%d id=%d", role, id);
            send_finalf(fd, "This account is temporarily locked after too many failed logins.\n"
                            "Try again in %d seconds.\n", locked_for);
            return -1;
        }

        LoginResult res = check_credentials(ctx, role, id, pwline);
        if (res == LOGIN_INACTIVE) {
            send_final(fd, "This account has been deactivated. Contact the bank.\n");
            return -1;
        }
        if (res == LOGIN_OK) {
            session_login_succeeded(ctx->sessions, role, id);
            int src = session_login(ctx->sessions, role, id);
            if (src == -1) {
                send_final(fd, "This account is already logged in from another session.\n");
                return -1;
            }
            if (src == -2) {
                send_final(fd, "Server is at capacity. Please try again later.\n");
                return -1;
            }
            bank_log_audit(ctx, "LOGIN role=%d id=%d", role, id);
            *out_id = id;
            return 0;
        }

        if (id)
            session_login_failed(ctx->sessions, role, id);
        bank_log_audit(ctx, "LOGIN_FAILED role=%d id=%d", role, id);

        if (attempt == LOGIN_MAX_ATTEMPTS) {
            send_final(fd, "Too many failed attempts. Goodbye.\n");
            return -1;
        }
        id_prompt = "Incorrect ID or password.\nEnter your ID: ";
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* per-connection loop                                                 */
/* ------------------------------------------------------------------ */

static const RoleMenu *menu_for(int role)
{
    switch (role) {
    case ROLE_CUSTOMER: return &CUSTOMER_MENU;
    case ROLE_EMPLOYEE: return &EMPLOYEE_MENU;
    case ROLE_MANAGER:  return &MANAGER_MENU;
    default:            return &ADMIN_MENU;
    }
}

void bank_handle_client_connection(BankCtx *ctx, int client_fd)
{
    /* A client idle at a prompt for CLIENT_IDLE_TIMEOUT seconds makes
     * read() fail with EAGAIN, which recv_line() reports as a
     * disconnect — freeing this process and its session slot. The send
     * timeout does the same for a client that stops reading. */
    struct timeval tv = { CLIENT_IDLE_TIMEOUT, 0 };
    setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(client_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    const char *banner = "";
    for (;;) {
        int role = select_role(client_fd, banner);
        int id;
        if (role < 0 || do_login(ctx, client_fd, role, &id) < 0)
            break;

        SessionEnd end = run_menu(ctx, client_fd, id, menu_for(role));

        /* The one place a session is closed, whatever ended it. */
        session_logout(ctx->sessions, role, id);
        bank_log_audit(ctx, "LOGOUT role=%d id=%d%s", role, id,
                       end == SESSION_DISCONNECT ? " (disconnected)" : "");

        if (end != SESSION_LOGOUT)
            break;
        banner = "Logged out successfully.\n\n";
    }

    if (net_timed_out)
        send_finalf(client_fd, "Session closed after %d seconds of inactivity.\n", CLIENT_IDLE_TIMEOUT);
    else if (net_shutdown_requested)
        send_final(client_fd, "The server is shutting down. Goodbye.\n");
}
