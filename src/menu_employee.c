/* menu_employee.c — the Bank Employee role's menu. */
#include "bank_ui.h"

#include "customer.h"
#include "employee.h"
#include "util.h"

#include <stdio.h>
#include <string.h>

#define LOANS_SHOWN 50

static int add_customer(BankCtx *ctx, int fd, int id, Msg *m)
{
    char first[NAME_LEN], last[NAME_LEN], pw[PASS_MAX + 1];
    money_t opening;
    int rc;

    if ((rc = ask_name(fd, "Customer first name: ", first)) != 0 ||
        (rc = ask_name(fd, "Customer last name: ", last)) != 0) {
        if (rc > 0) msg_invalid_name(m);
        return rc < 0 ? -1 : 0;
    }
    if ((rc = ask_new_password(fd, "Set initial password: ", pw)) != 0) {
        if (rc > 0) msg_invalid_password(m);
        return rc < 0 ? -1 : 0;
    }
    if ((rc = ask_money_allow_zero(fd, "Opening deposit amount (0 for none): ", &opening)) != 0) {
        if (rc > 0) msg_invalid_money(m);
        return rc < 0 ? -1 : 0;
    }

    Customer cust;
    rc = employee_add_customer(&ctx->customers, &ctx->transactions, first, last, pw, opening, &cust);
    if (rc == 0) {
        bank_log_audit(ctx, "ADD_CUSTOMER by_employee=%d customer=%d", id, cust.user_id);
        msgf(m, "Customer created with ID #%d.\n\n", cust.user_id);
    } else if (rc == ERR_UNFINISHED) {
        msg_unfinished(m);
    } else {
        msgf(m, "Could not create customer.\n\n");
    }
    return 0;
}

static int modify_customer(BankCtx *ctx, int fd, int id, Msg *m)
{
    int cid;
    int rc = ask_id(fd, "Customer ID to modify: ", &cid);
    if (rc != 0) {
        if (rc > 0) msgf(m, "Invalid customer ID.\n\n");
        return rc < 0 ? -1 : 0;
    }
    Customer cur;
    if (customer_find(&ctx->customers, cid, &cur, NULL) != 0) {
        msgf(m, "Customer #%d not found.\n\n", cid);
        return 0;
    }
    char first[NAME_LEN], last[NAME_LEN];
    rc = ask_new_names(fd, cur.first_name, cur.last_name, first, last);
    if (rc != 0) {
        if (rc > 0) msg_invalid_name(m);
        return rc < 0 ? -1 : 0;
    }
    if (customer_update_details(&ctx->customers, cid, first, last) == 0) {
        bank_log_audit(ctx, "MODIFY_CUSTOMER by_employee=%d customer=%d", id, cid);
        msgf(m, "Customer #%d updated.\n\n", cid);
    } else {
        msgf(m, "Update failed.\n\n");
    }
    return 0;
}

static int view_assigned(BankCtx *ctx, int id, Msg *m)
{
    Loan arr[LOANS_SHOWN];
    int count = 0, total = 0;
    if (employee_get_assigned_loans(&ctx->loans, id, arr, LOANS_SHOWN, &count, &total) != 0) {
        msgf(m, "Could not read loans.\n\n");
        return 0;
    }
    msgf(m, "Loans assigned to you (%d):\n", total);
    for (int i = 0; i < count; i++) {
        char a[32];
        msgf(m, "  Loan #%-5d customer=%-5d amount=%14s  status=%s\n", arr[i].loan_id,
             arr[i].user_id, fmt_money(a, sizeof(a), arr[i].amount), arr[i].status);
    }
    if (total > count)
        msgf(m, "  ... and %d more\n", total - count);
    msgf(m, "\n");
    return 0;
}

static int decide_loan(BankCtx *ctx, int fd, int id, Msg *m)
{
    int loan_id;
    int rc = ask_id(fd, "Loan ID to decide: ", &loan_id);
    if (rc != 0) {
        if (rc > 0) msgf(m, "Invalid loan ID.\n\n");
        return rc < 0 ? -1 : 0;
    }
    char decision[LINE_SIZE];
    if (ask_line(fd, "Decision - enter 'approve' or 'reject': ", decision, sizeof(decision)) < 0)
        return -1;

    const char *status = NULL;
    if (strcmp(decision, "approve") == 0 || strcmp(decision, "a") == 0)
        status = LOAN_APPROVED;
    else if (strcmp(decision, "reject") == 0 || strcmp(decision, "r") == 0)
        status = LOAN_REJECTED;
    if (!status) {
        msgf(m, "Unrecognized decision.\n\n");
        return 0;
    }

    rc = employee_decide_loan(&ctx->loans, &ctx->employees, &ctx->customers, &ctx->transactions,
                              id, loan_id, status);
    switch (rc) {
    case 0:
        bank_log_audit(ctx, "LOAN_DECISION employee=%d loan=%d decision=%s", id, loan_id, status);
        msgf(m, "Loan #%d marked %s.%s\n\n", loan_id, status,
             strcmp(status, LOAN_APPROVED) == 0 ? " The amount was credited to the customer." : "");
        break;
    case -1: msgf(m, "Loan #%d not found.\n\n", loan_id); break;
    case -2: msgf(m, "That loan isn't assigned to you or was already decided.\n\n"); break;
    case -4: msgf(m, "Can't approve: the customer's account is inactive. The loan is unchanged.\n\n"); break;
    case ERR_UNFINISHED: msg_unfinished(m); break;
    default: msgf(m, "Server error; the loan and the customer's balance are unchanged.\n\n"); break;
    }
    return 0;
}

static int view_passbook(BankCtx *ctx, int fd, Msg *m)
{
    int cid;
    int rc = ask_id(fd, "Customer ID: ", &cid);
    if (rc != 0) {
        if (rc > 0) msgf(m, "Invalid customer ID.\n\n");
        return rc < 0 ? -1 : 0;
    }
    Customer c;
    if (customer_find(&ctx->customers, cid, &c, NULL) != 0) {
        msgf(m, "Customer #%d not found.\n\n", cid);
        return 0;
    }
    return do_show_history(ctx, fd, m, cid);
}

static int handle(BankCtx *ctx, int fd, int id, int choice, Msg *m)
{
    switch (choice) {
    case EMP_OPT_ADD_CUSTOMER:    return add_customer(ctx, fd, id, m);
    case EMP_OPT_MODIFY_CUSTOMER: return modify_customer(ctx, fd, id, m);
    case EMP_OPT_VIEW_ASSIGNED:   return view_assigned(ctx, id, m);
    case EMP_OPT_PROCESS_LOAN:    return decide_loan(ctx, fd, id, m);
    case EMP_OPT_VIEW_CUST_TXNS:  return view_passbook(ctx, fd, m);
    case EMP_OPT_CHANGE_PASS:
        return do_change_password(ctx, fd, m, &ctx->employees, id, ROLE_EMPLOYEE, employee_change_password);
    default:
        msgf(m, "Invalid choice.\n\n");
        return 0;
    }
}

const RoleMenu EMPLOYEE_MENU = {
    ROLE_EMPLOYEE,
    "---- Bank Employee Menu ----\n"
    "1) Add New Customer\n"
    "2) Modify Customer Details\n"
    "3) View Assigned Loan Applications\n"
    "4) Approve/Reject a Loan\n"
    "5) View Customer Transactions (Passbook)\n"
    "6) Change Password\n"
    "7) Logout\n"
    "8) Exit\n"
    "Enter choice: ",
    EMP_OPT_LOGOUT,
    EMP_OPT_EXIT,
    handle,
};
