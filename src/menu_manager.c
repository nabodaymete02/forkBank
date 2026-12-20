/* menu_manager.c — the Manager role's menu. */
#include "bank_ui.h"

#include "manager.h"
#include "util.h"

#include <limits.h>
#include <string.h>

#define LIST_SHOWN 30

static int set_customer_status(BankCtx *ctx, int fd, int id, Msg *m)
{
    int cid;
    int rc = ask_id(fd, "Customer ID: ", &cid);
    if (rc != 0) {
        if (rc > 0) msgf(m, "Invalid customer ID.\n\n");
        return rc < 0 ? -1 : 0;
    }
    char which[LINE_SIZE];
    if (ask_line(fd, "Enter 'activate' or 'deactivate': ", which, sizeof(which)) < 0)
        return -1;

    const char *status = NULL;
    if (strcmp(which, "activate") == 0 || strcmp(which, "a") == 0)
        status = STATUS_ACTIVE;
    else if (strcmp(which, "deactivate") == 0 || strcmp(which, "d") == 0)
        status = STATUS_INACTIVE;
    if (!status) {
        msgf(m, "Unrecognized choice.\n\n");
        return 0;
    }

    rc = manager_set_customer_status(&ctx->customers, cid, status);
    if (rc == 0) {
        bank_log_audit(ctx, "CUSTOMER_STATUS manager=%d customer=%d status=%s", id, cid, status);
        msgf(m, "Customer #%d is now %s.\n\n", cid, status);
    } else if (rc == -1) {
        msgf(m, "Customer #%d not found.\n\n", cid);
    } else {
        msgf(m, "Update failed (server error).\n\n");
    }
    return 0;
}

static int assign_loan(BankCtx *ctx, int fd, int id, Msg *m)
{
    /* The pending list and the employee list are part of the prompt,
     * so the manager sees them *before* choosing. */
    Msg p;
    msg_reset(&p);

    Loan pending[LIST_SHOWN];
    int count = 0, total = 0;
    loan_list_by_status(&ctx->loans, LOAN_PENDING, pending, LIST_SHOWN, &count, &total);
    if (total == 0) {
        msgf(m, "There are no pending loan applications.\n\n");
        return 0;
    }
    msgf(&p, "Pending loans (%d):\n", total);
    for (int i = 0; i < count; i++) {
        char a[32];
        msgf(&p, "  Loan #%-5d customer=%-5d amount=%14s\n", pending[i].loan_id,
             pending[i].user_id, fmt_money(a, sizeof(a), pending[i].amount));
    }
    if (total > count)
        msgf(&p, "  ... and %d more\n", total - count);

    msgf(&p, "Active employees:\n");
    off_t cursor = 0;
    Employee e;
    while (table_scan(&ctx->employees, &cursor, &e) == 1)
        if (strcmp(e.status, STATUS_ACTIVE) == 0)
            msgf(&p, "  Employee #%-5d %s %s (%d loans waiting)\n", e.employee_id, e.first_name,
                 e.last_name, e.loan_count);
    msgf(&p, "\nLoan ID to assign: ");

    int loan_id, employee_id;
    int rc = ask_id(fd, p.buf, &loan_id);
    if (rc != 0) {
        if (rc > 0) msgf(m, "Invalid loan ID.\n\n");
        return rc < 0 ? -1 : 0;
    }
    rc = ask_id(fd, "Employee ID to assign it to: ", &employee_id);
    if (rc != 0) {
        if (rc > 0) msgf(m, "Invalid employee ID.\n\n");
        return rc < 0 ? -1 : 0;
    }

    rc = manager_assign_loan_to_employee(&ctx->loans, &ctx->employees, loan_id, employee_id);
    if (rc == 0) {
        bank_log_audit(ctx, "LOAN_ASSIGN manager=%d loan=%d employee=%d", id, loan_id, employee_id);
        msgf(m, "Loan #%d assigned to employee #%d.\n\n", loan_id, employee_id);
    } else if (rc == -1) {
        msgf(m, "Loan or employee not found.\n\n");
    } else if (rc == -2) {
        msgf(m, "Could not assign (loan not pending, employee inactive, or employee's list is full).\n\n");
    } else if (rc == ERR_UNFINISHED) {
        msg_unfinished(m);
    } else {
        msgf(m, "Could not assign (server error); nothing was changed.\n\n");
    }
    return 0;
}

static int review_feedback(BankCtx *ctx, int fd, int id, Msg *m)
{
    Msg p;
    msg_reset(&p);

    Feedback pending[LIST_SHOWN];
    int count = 0, total = 0;
    feedback_list_by_status(&ctx->feedback, FEEDBACK_PENDING, pending, LIST_SHOWN, &count, &total);
    if (total == 0) {
        msgf(m, "There is no pending feedback.\n\n");
        return 0;
    }
    msgf(&p, "Pending feedback (%d):\n", total);
    for (int i = 0; i < count; i++)
        msgf(&p, "  #%-5d customer=%-5d: %s\n", pending[i].feedback_id, pending[i].customer_id,
             pending[i].message);
    if (total > count)
        msgf(&p, "  ... and %d more\n", total - count);
    msgf(&p, "\nFeedback ID to mark reviewed (0 to skip): ");

    int fid;
    int rc = ask_int_range(fd, p.buf, 0, INT_MAX, &fid);
    if (rc != 0) {
        if (rc > 0) msgf(m, "Invalid feedback ID.\n\n");
        return rc < 0 ? -1 : 0;
    }
    if (fid == 0)
        return 0;

    rc = manager_review_feedback(&ctx->feedback, fid);
    if (rc == 0) {
        bank_log_audit(ctx, "FEEDBACK_REVIEWED manager=%d feedback=%d", id, fid);
        msgf(m, "Feedback #%d marked reviewed.\n\n", fid);
    } else {
        msgf(m, "Feedback #%d not found or already reviewed.\n\n", fid);
    }
    return 0;
}

static int bank_report(BankCtx *ctx, Msg *m)
{
    BankReport r;
    if (manager_bank_report(&ctx->customers, &ctx->loans, &ctx->employees, &ctx->feedback, &r) != 0) {
        msgf(m, "Could not build the report.\n\n");
        return 0;
    }
    static const char *names[4] = { "pending", "assigned", "approved", "rejected" };
    char a[32], b[32];

    msgf(m, "==== Bank Report ====\n");
    msgf(m, "Customers:  %d active, %d inactive\n", r.customers_active, r.customers_inactive);
    msgf(m, "Total deposits held:     %s\n", fmt_money(a, sizeof(a), r.total_deposits));
    msgf(m, "Total loans outstanding: %s\n", fmt_money(b, sizeof(b), r.total_outstanding));
    msgf(m, "Loan applications:\n");
    for (int i = 0; i < 4; i++)
        msgf(m, "  %-9s %5d   amount %14s\n", names[i], r.loans_by_status[i],
             fmt_money(a, sizeof(a), r.loan_amount_by_status[i]));
    msgf(m, "Employees:  %d active, %d inactive\n", r.employees_active, r.employees_inactive);
    msgf(m, "Feedback:   %d pending, %d reviewed\n\n", r.feedback_pending, r.feedback_reviewed);
    return 0;
}

static int handle(BankCtx *ctx, int fd, int id, int choice, Msg *m)
{
    switch (choice) {
    case MGR_OPT_SET_CUST_STATUS: return set_customer_status(ctx, fd, id, m);
    case MGR_OPT_ASSIGN_LOAN:     return assign_loan(ctx, fd, id, m);
    case MGR_OPT_REVIEW_FEEDBACK: return review_feedback(ctx, fd, id, m);
    case MGR_OPT_REPORT:          return bank_report(ctx, m);
    case MGR_OPT_CHANGE_PASS:
        return do_change_password(ctx, fd, m, &ctx->managers, id, ROLE_MANAGER, manager_change_password);
    default:
        msgf(m, "Invalid choice.\n\n");
        return 0;
    }
}

const RoleMenu MANAGER_MENU = {
    ROLE_MANAGER,
    "---- Manager Menu ----\n"
    "1) Activate/Deactivate Customer Account\n"
    "2) Assign Loan Application to an Employee\n"
    "3) Review Customer Feedback\n"
    "4) Bank Report\n"
    "5) Change Password\n"
    "6) Logout\n"
    "7) Exit\n"
    "Enter choice: ",
    MGR_OPT_LOGOUT,
    MGR_OPT_EXIT,
    handle,
};
