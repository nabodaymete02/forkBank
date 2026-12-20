#include "bank_ui.h"

#include "admin.h"
#include "customer.h"
#include "employee.h"
#include "manager.h"
#include "net.h"
#include "transaction.h"
#include "util.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define HISTORY_MAX 40

/* ------------------------------------------------------------------ */
/* output accumulator                                                  */
/* ------------------------------------------------------------------ */

static const char TRUNC_NOTE[] = "... (output truncated)\n";

void msg_reset(Msg *m)
{
    m->buf[0] = '\0';
    m->used = 0;
    m->truncated = 0;
}

void msgf(Msg *m, const char *fmt, ...)
{
    if (m->truncated)
        return;
    size_t limit = sizeof(m->buf) - sizeof(TRUNC_NOTE);
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(m->buf + m->used, limit - m->used, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if (m->used + (size_t)n >= limit) {
        /* Didn't fit: cut back to the last complete line, then note it. */
        m->buf[m->used] = '\0';
        strcat(m->buf, TRUNC_NOTE);
        m->used = strlen(m->buf);
        m->truncated = 1;
        return;
    }
    m->used += (size_t)n;
}

/* ------------------------------------------------------------------ */
/* prompts                                                             */
/* ------------------------------------------------------------------ */

int ask_line(int fd, const char *prompt, char *buf, size_t bufsize)
{
    if (send_prompt(fd, prompt) < 0)
        return -1;
    if (recv_line(fd, buf, bufsize) < 0)
        return -1;
    trim(buf);
    return 0;
}

int ask_int_range(int fd, const char *prompt, int lo, int hi, int *out)
{
    char line[LINE_SIZE];
    if (ask_line(fd, prompt, line, sizeof(line)) < 0)
        return -1;
    return parse_int_range(line, lo, hi, out) == 0 ? 0 : 1;
}

int ask_id(int fd, const char *prompt, int *out)
{
    return ask_int_range(fd, prompt, 1, INT_MAX, out);
}

int ask_money(int fd, const char *prompt, money_t *out)
{
    char line[LINE_SIZE];
    if (ask_line(fd, prompt, line, sizeof(line)) < 0)
        return -1;
    return parse_money(line, out) == 0 ? 0 : 1;
}

int ask_money_allow_zero(int fd, const char *prompt, money_t *out)
{
    char line[LINE_SIZE];
    if (ask_line(fd, prompt, line, sizeof(line)) < 0)
        return -1;
    return parse_money_allow_zero(line, out) == 0 ? 0 : 1;
}

int ask_name(int fd, const char *prompt, char out[NAME_LEN])
{
    char line[LINE_SIZE];
    if (ask_line(fd, prompt, line, sizeof(line)) < 0)
        return -1;
    if (valid_text(line, NAME_LEN - 1) != 0)
        return 1;
    strcpy(out, line);
    return 0;
}

int ask_new_password(int fd, const char *prompt, char out[PASS_MAX + 1])
{
    char line[LINE_SIZE];
    if (ask_line(fd, prompt, line, sizeof(line)) < 0)
        return -1;
    if (valid_password(line) != 0)
        return 1;
    strcpy(out, line);
    return 0;
}

int ask_new_names(int fd, const char *cur_first, const char *cur_last,
                  char first[NAME_LEN], char last[NAME_LEN])
{
    char prompt[LINE_SIZE], line[LINE_SIZE];

    snprintf(prompt, sizeof(prompt), "Current first name: %s\nNew first name (blank = keep): ", cur_first);
    if (ask_line(fd, prompt, line, sizeof(line)) < 0)
        return -1;
    if (line[0] == '\0')
        snprintf(first, NAME_LEN, "%s", cur_first);
    else if (valid_text(line, NAME_LEN - 1) == 0)
        strcpy(first, line); /* length checked just above */
    else
        return 1;

    snprintf(prompt, sizeof(prompt), "Current last name: %s\nNew last name (blank = keep): ", cur_last);
    if (ask_line(fd, prompt, line, sizeof(line)) < 0)
        return -1;
    if (line[0] == '\0')
        snprintf(last, NAME_LEN, "%s", cur_last);
    else if (valid_text(line, NAME_LEN - 1) == 0)
        strcpy(last, line);
    else
        return 1;
    return 0;
}

void msg_invalid_money(Msg *m)
{
    msgf(m, "Invalid amount. Enter a positive number with at most 2 decimals "
            "(e.g. 250 or 99.50), up to 1000000000.00.\n\n");
}

void msg_invalid_name(Msg *m)
{
    msgf(m, "Invalid name. Use 1-%d printable characters.\n\n", NAME_LEN - 1);
}

void msg_unfinished(Msg *m)
{
    msgf(m, "The server recorded your request but could not finish applying it. It will be "
            "completed automatically.\nCheck your balance and history before trying again.\n\n");
}

void msg_invalid_password(Msg *m)
{
    msgf(m, "Invalid password. Use %d-%d characters with no spaces.\n\n", PASS_MIN, PASS_MAX);
}

/* ------------------------------------------------------------------ */
/* shared actions                                                      */
/* ------------------------------------------------------------------ */

int do_change_password(BankCtx *ctx, int fd, Msg *m, Table *t, int id, int role, change_pw_fn fn)
{
    char oldpw[LINE_SIZE], newpw[PASS_MAX + 1], confirm[LINE_SIZE];
    if (ask_line(fd, "Enter current password: ", oldpw, sizeof(oldpw)) < 0)
        return -1;
    int rc = ask_new_password(fd, "Enter new password: ", newpw);
    if (rc < 0)
        return -1;
    if (rc > 0) {
        msg_invalid_password(m);
        return 0;
    }
    if (ask_line(fd, "Re-enter new password: ", confirm, sizeof(confirm)) < 0)
        return -1;
    if (strcmp(newpw, confirm) != 0) {
        msgf(m, "The new passwords didn't match. Password not changed.\n\n");
        return 0;
    }

    rc = fn(t, id, oldpw, newpw);
    if (rc == 0) {
        bank_log_audit(ctx, "CHANGE_PASSWORD role=%d id=%d", role, id);
        msgf(m, "Password changed.\n\n");
    } else if (rc == -2) {
        msgf(m, "Current password incorrect.\n\n");
    } else {
        msgf(m, "Could not change password (server error).\n\n");
    }
    return 0;
}

int do_show_history(BankCtx *ctx, int fd, Msg *m, int customer_id)
{
    char from[LINE_SIZE], to[LINE_SIZE];
    if (ask_line(fd, "From date YYYY-MM-DD (blank = from the start): ", from, sizeof(from)) < 0 ||
        ask_line(fd, "To date YYYY-MM-DD (blank = up to today): ", to, sizeof(to)) < 0)
        return -1;
    if (valid_date_or_empty(from) != 0 || valid_date_or_empty(to) != 0) {
        msgf(m, "Invalid date. Use the form 2026-12-31, or leave it blank.\n\n");
        return 0;
    }

    Transaction arr[HISTORY_MAX];
    int count = 0, total = 0;
    if (transaction_list_by_customer(&ctx->transactions, customer_id, from, to,
                                     arr, HISTORY_MAX, &count, &total) != 0) {
        msgf(m, "Could not read transaction history.\n\n");
        return 0;
    }

    msgf(m, "Transactions for customer #%d", customer_id);
    if (from[0] || to[0])
        msgf(m, " from %s to %s", from[0] ? from : "start", to[0] ? to : "today");
    if (total > count)
        msgf(m, " (showing the latest %d of %d)", count, total);
    else
        msgf(m, " (%d)", total);
    msgf(m, ":\n  %-6s %-19s %-15s %14s %14s\n", "ID", "Date", "Type", "Amount", "Balance");

    for (int i = 0; i < count; i++) {
        char amt[32], bal[32];
        fmt_money(amt, sizeof(amt), arr[i].amount);
        fmt_money(bal, sizeof(bal), arr[i].balance_after);
        msgf(m, "  #%-5d %-19s %-15s %14s %14s\n", arr[i].transaction_id, arr[i].timestamp,
             arr[i].type, amt, bal);
    }
    msgf(m, "\n");
    return 0;
}

/* ------------------------------------------------------------------ */
/* the menu loop                                                       */
/* ------------------------------------------------------------------ */

int account_is_active(BankCtx *ctx, int role, int id)
{
    switch (role) {
    case ROLE_CUSTOMER: {
        Customer c;
        return customer_find(&ctx->customers, id, &c, NULL) == 0 && strcmp(c.status, STATUS_ACTIVE) == 0;
    }
    case ROLE_EMPLOYEE: {
        Employee e;
        return employee_find(&ctx->employees, id, &e, NULL) == 0 && strcmp(e.status, STATUS_ACTIVE) == 0;
    }
    case ROLE_MANAGER: {
        Manager mg;
        return manager_find(&ctx->managers, id, &mg, NULL) == 0;
    }
    default: {
        Admin a;
        return admin_find(&ctx->admins, id, &a, NULL) == 0;
    }
    }
}

SessionEnd run_menu(BankCtx *ctx, int fd, int id, const RoleMenu *menu)
{
    Msg m;
    msg_reset(&m);

    for (;;) {
        if (!account_is_active(ctx, menu->role, id)) {
            send_final(fd, "Your account was deactivated, removed or changed role by the bank.\n"
                           "You have been signed out.\n");
            return SESSION_EXIT;
        }

        char prompt[BUF_SIZE];
        snprintf(prompt, sizeof(prompt), "%s%s", m.buf, menu->menu_text);
        char line[LINE_SIZE];
        if (ask_line(fd, prompt, line, sizeof(line)) < 0)
            return SESSION_DISCONNECT;
        msg_reset(&m);

        int choice;
        if (parse_int_range(line, 1, menu->exit_opt, &choice) != 0) {
            msgf(&m, "Invalid choice. Enter a number from 1 to %d.\n\n", menu->exit_opt);
            continue;
        }
        if (choice == menu->logout_opt)
            return SESSION_LOGOUT;
        if (choice == menu->exit_opt) {
            send_final(fd, "Goodbye!\n");
            return SESSION_EXIT;
        }
        if (menu->handle(ctx, fd, id, choice, &m) < 0)
            return SESSION_DISCONNECT;
    }
}
