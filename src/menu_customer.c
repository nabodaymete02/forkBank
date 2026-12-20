/* menu_customer.c — the Customer role's menu (self-service banking). */
#include "bank_ui.h"

#include "customer.h"
#include "feedback.h"
#include "loan.h"
#include "util.h"

#include <stdio.h>
#include <string.h>

#define LOANS_SHOWN 30

/* Turns a customer.c error code into a sentence for the menu. */
static void money_error(Msg *m, int rc, const char *what)
{
    switch (rc) {
    case -1:               msgf(m, "%s failed: account not found.\n\n", what); break;
    case -2:               msgf(m, "%s failed: insufficient funds.\n\n", what); break;
    case CUST_ERR_INACTIVE: msgf(m, "%s failed: the account is inactive.\n\n", what); break;
    case CUST_ERR_LIMIT:   msgf(m, "%s failed: the balance would exceed the bank's limit.\n\n", what); break;
    case ERR_UNFINISHED:   msg_unfinished(m); break;
    default:               msgf(m, "%s failed: server error, nothing was changed.\n\n", what); break;
    }
}

static int show_balance(BankCtx *ctx, int id, Msg *m)
{
    Customer c;
    if (customer_get(&ctx->customers, id, &c) != 0) {
        msgf(m, "Could not retrieve balance.\n\n");
        return 0;
    }
    char bal[32], loan[32];
    msgf(m, "Balance: %s\nOutstanding loan: %s\n\n",
         fmt_money(bal, sizeof(bal), c.balance), fmt_money(loan, sizeof(loan), c.loan));
    return 0;
}

/* Deposit and withdraw differ only in the operation and wording. */
static int deposit_or_withdraw(BankCtx *ctx, int fd, int id, Msg *m, int deposit)
{
    money_t amt;
    int rc = ask_money(fd, deposit ? "Enter amount to deposit: " : "Enter amount to withdraw: ", &amt);
    if (rc < 0)
        return -1;
    if (rc > 0) {
        msg_invalid_money(m);
        return 0;
    }
    rc = deposit ? customer_deposit(&ctx->customers, &ctx->transactions, id, amt)
                 : customer_withdraw(&ctx->customers, &ctx->transactions, id, amt);
    char a[32];
    fmt_money(a, sizeof(a), amt);
    if (rc == 0) {
        bank_log_audit(ctx, "%s customer=%d amount=%s", deposit ? "DEPOSIT" : "WITHDRAW", id, a);
        msgf(m, "%s %s.\n\n", deposit ? "Deposited" : "Withdrew", a);
    } else {
        money_error(m, rc, deposit ? "Deposit" : "Withdrawal");
    }
    return 0;
}

static int transfer(BankCtx *ctx, int fd, int id, Msg *m)
{
    int dest;
    int rc = ask_id(fd, "Enter destination customer ID: ", &dest);
    if (rc < 0)
        return -1;
    if (rc > 0) {
        msgf(m, "Invalid customer ID.\n\n");
        return 0;
    }
    if (dest == id) {
        msgf(m, "You can't transfer to your own account.\n\n");
        return 0;
    }
    money_t amt;
    rc = ask_money(fd, "Enter amount to transfer: ", &amt);
    if (rc < 0)
        return -1;
    if (rc > 0) {
        msg_invalid_money(m);
        return 0;
    }

    rc = customer_transfer(&ctx->customers, &ctx->transactions, id, dest, amt);
    char a[32];
    fmt_money(a, sizeof(a), amt);
    if (rc == 0) {
        bank_log_audit(ctx, "TRANSFER from=%d to=%d amount=%s", id, dest, a);
        msgf(m, "Transferred %s to customer #%d.\n\n", a, dest);
    } else if (rc == -1) {
        msgf(m, "Destination account #%d not found.\n\n", dest);
    } else if (rc == CUST_ERR_INACTIVE) {
        msgf(m, "Transfer failed: your account or the destination account is inactive.\n\n");
    } else {
        money_error(m, rc, "Transfer");
    }
    return 0;
}

static int apply_loan(BankCtx *ctx, int fd, int id, Msg *m)
{
    money_t amt;
    int rc = ask_money(fd, "Enter loan amount requested: ", &amt);
    if (rc < 0)
        return -1;
    if (rc > 0) {
        msg_invalid_money(m);
        return 0;
    }
    Loan loan;
    char a[32];
    fmt_money(a, sizeof(a), amt);
    if (loan_apply(&ctx->loans, id, amt, &loan) == 0) {
        bank_log_audit(ctx, "LOAN_APPLY customer=%d loan=%d amount=%s", id, loan.loan_id, a);
        msgf(m, "Loan application #%d submitted for %s (status: pending).\n\n", loan.loan_id, a);
    } else {
        msgf(m, "Could not submit loan application.\n\n");
    }
    return 0;
}

static int view_loans(BankCtx *ctx, int id, Msg *m)
{
    Loan arr[LOANS_SHOWN];
    int count = 0, total = 0;
    if (loan_list_by_user(&ctx->loans, id, arr, LOANS_SHOWN, &count, &total) != 0) {
        msgf(m, "Could not read your loans.\n\n");
        return 0;
    }
    msgf(m, "Your loan applications (%d):\n", total);
    for (int i = 0; i < count; i++) {
        char a[32];
        msgf(m, "  Loan #%-5d amount=%14s  status=%s\n", arr[i].loan_id,
             fmt_money(a, sizeof(a), arr[i].amount), arr[i].status);
    }
    if (total > count)
        msgf(m, "  ... and %d more\n", total - count);

    Customer c;
    if (customer_get(&ctx->customers, id, &c) == 0) {
        char o[32];
        msgf(m, "Outstanding loan balance: %s\n", fmt_money(o, sizeof(o), c.loan));
    }
    msgf(m, "\n");
    return 0;
}

static int repay_loan(BankCtx *ctx, int fd, int id, Msg *m)
{
    Customer c;
    if (customer_get(&ctx->customers, id, &c) != 0) {
        msgf(m, "Could not read your account.\n\n");
        return 0;
    }
    if (c.loan <= 0) {
        msgf(m, "You have no outstanding loan.\n\n");
        return 0;
    }
    char prompt[LINE_SIZE], owed[32], bal[32];
    snprintf(prompt, sizeof(prompt), "Outstanding loan: %s   Balance: %s\nEnter amount to repay: ",
             fmt_money(owed, sizeof(owed), c.loan), fmt_money(bal, sizeof(bal), c.balance));
    money_t amt;
    int rc = ask_money(fd, prompt, &amt);
    if (rc < 0)
        return -1;
    if (rc > 0) {
        msg_invalid_money(m);
        return 0;
    }

    rc = customer_repay_loan(&ctx->customers, &ctx->transactions, id, amt);
    char a[32];
    fmt_money(a, sizeof(a), amt);
    if (rc == 0) {
        bank_log_audit(ctx, "LOAN_REPAY customer=%d amount=%s", id, a);
        msgf(m, "Repaid %s of your loan.\n\n", a);
    } else if (rc == -2) {
        msgf(m, "Repayment failed: the amount is more than your balance or more than you owe.\n\n");
    } else {
        money_error(m, rc, "Repayment");
    }
    return 0;
}

static int add_feedback(BankCtx *ctx, int fd, int id, Msg *m)
{
    char text[LINE_SIZE];
    if (ask_line(fd, "Enter your feedback: ", text, sizeof(text)) < 0)
        return -1;
    if (valid_text(text, MSG_LEN - 1) != 0) {
        msgf(m, "Feedback must be 1-%d printable characters.\n\n", MSG_LEN - 1);
        return 0;
    }
    Feedback fb;
    if (feedback_submit(&ctx->feedback, id, text, &fb) == 0) {
        bank_log_audit(ctx, "FEEDBACK customer=%d feedback=%d", id, fb.feedback_id);
        msgf(m, "Feedback #%d submitted. Thank you.\n\n", fb.feedback_id);
    } else {
        msgf(m, "Could not submit feedback.\n\n");
    }
    return 0;
}

static int handle(BankCtx *ctx, int fd, int id, int choice, Msg *m)
{
    switch (choice) {
    case CUST_OPT_BALANCE:      return show_balance(ctx, id, m);
    case CUST_OPT_DEPOSIT:      return deposit_or_withdraw(ctx, fd, id, m, 1);
    case CUST_OPT_WITHDRAW:     return deposit_or_withdraw(ctx, fd, id, m, 0);
    case CUST_OPT_TRANSFER:     return transfer(ctx, fd, id, m);
    case CUST_OPT_APPLY_LOAN:   return apply_loan(ctx, fd, id, m);
    case CUST_OPT_VIEW_LOANS:   return view_loans(ctx, id, m);
    case CUST_OPT_REPAY_LOAN:   return repay_loan(ctx, fd, id, m);
    case CUST_OPT_CHANGE_PASS:
        return do_change_password(ctx, fd, m, &ctx->customers, id, ROLE_CUSTOMER, customer_change_password);
    case CUST_OPT_ADD_FEEDBACK: return add_feedback(ctx, fd, id, m);
    case CUST_OPT_VIEW_HISTORY: return do_show_history(ctx, fd, m, id);
    default:
        msgf(m, "Invalid choice.\n\n");
        return 0;
    }
}

const RoleMenu CUSTOMER_MENU = {
    ROLE_CUSTOMER,
    "---- Customer Menu ----\n"
    " 1) View Balance\n"
    " 2) Deposit Money\n"
    " 3) Withdraw Money\n"
    " 4) Transfer Funds\n"
    " 5) Apply for a Loan\n"
    " 6) View My Loans\n"
    " 7) Repay Loan\n"
    " 8) Change Password\n"
    " 9) Add Feedback\n"
    "10) View Transaction History\n"
    "11) Logout\n"
    "12) Exit\n"
    "Enter choice: ",
    CUST_OPT_LOGOUT,
    CUST_OPT_EXIT,
    handle,
};
