#include "employee.h"
#include "util.h"
#include "wal.h"

#include <fcntl.h>
#include <string.h>

int employee_find(const Table *t, int employee_id, Employee *out, off_t *offset)
{
    return table_find(t, employee_id, out, offset);
}

int employee_create_hashed(Table *t, const char *first, const char *last,
                           const char *hash, Employee *out)
{
    Employee rec;
    memset(&rec, 0, sizeof(rec));
    strncpy(rec.first_name, first, NAME_LEN - 1);
    strncpy(rec.last_name, last, NAME_LEN - 1);
    strncpy(rec.password, hash, HASH_LEN - 1);
    strncpy(rec.status, STATUS_ACTIVE, STATUS_LEN - 1);
    rec.loan_count = 0;

    if (table_append(t, &rec) < 0)
        return -3;
    if (out)
        *out = rec;
    return 0;
}

int employee_create(Table *t, const char *first, const char *last,
                    const char *password, Employee *out)
{
    char hash[HASH_LEN];
    if (password_hash(password, hash) < 0)
        return -3;
    return employee_create_hashed(t, first, last, hash, out);
}

struct pw_ctx { const char *old_pw, *new_pw; };
static int mutate_change_pw(void *vrec, void *vctx)
{
    Employee *rec = vrec;
    struct pw_ctx *ctx = vctx;
    if (!password_verify(ctx->old_pw, rec->password))
        return -2;
    return password_hash(ctx->new_pw, rec->password) == 0 ? 0 : -3;
}

int employee_change_password(Table *t, int employee_id, const char *old_pw, const char *new_pw)
{
    struct pw_ctx ctx = { old_pw, new_pw };
    return table_update(t, employee_id, mutate_change_pw, &ctx);
}

struct details_ctx { const char *first, *last; };
static int mutate_details(void *vrec, void *vctx)
{
    Employee *rec = vrec;
    struct details_ctx *ctx = vctx;
    memset(rec->first_name, 0, NAME_LEN);
    memset(rec->last_name, 0, NAME_LEN);
    strncpy(rec->first_name, ctx->first, NAME_LEN - 1);
    strncpy(rec->last_name, ctx->last, NAME_LEN - 1);
    return 0;
}

int employee_update_details(Table *t, int employee_id, const char *first, const char *last)
{
    struct details_ctx ctx = { first, last };
    return table_update(t, employee_id, mutate_details, &ctx);
}

static int mutate_status(void *vrec, void *vctx)
{
    Employee *rec = vrec;
    const char *status = vctx;
    memset(rec->status, 0, STATUS_LEN);
    strncpy(rec->status, status, STATUS_LEN - 1);
    if (strcmp(status, STATUS_ACTIVE) != 0)
        rec->loan_count = 0; /* their loans go back to the pending queue */
    return 0;
}

int employee_set_status(Table *t, int employee_id, const char *status)
{
    return table_update(t, employee_id, mutate_status, (void *)status);
}

int employee_remove(Table *t, int employee_id, Employee *out)
{
    Employee tmp;
    return table_remove_id(t, employee_id, out ? out : &tmp);
}

/* Takes loan_id off an employee's waiting list (used by employee_decide_loan,
 * inside its journaled transaction). */
static int mutate_remove_loan(void *vrec, void *vctx)
{
    Employee *rec = vrec;
    int loan_id = *(int *)vctx;
    for (int i = 0; i < rec->loan_count; i++) {
        if (rec->assigned_loans[i] == loan_id) {
            rec->assigned_loans[i] = rec->assigned_loans[--rec->loan_count];
            rec->assigned_loans[rec->loan_count] = 0;
            return 0;
        }
    }
    return -2; /* not on the list: nothing to write */
}

int employee_add_customer(Table *cust_t, Table *txn_t, const char *first, const char *last,
                          const char *password, money_t opening_balance, Customer *out)
{
    if (opening_balance < 0)
        return -2;
    return customer_create(cust_t, txn_t, first, last, password, opening_balance, out);
}

int employee_get_assigned_loans(const Table *loan_t, int employee_id, Loan *out_arr, int max,
                                int *count, int *total)
{
    return loan_list_by_employee(loan_t, employee_id, out_arr, max, count, total) < 0 ? -3 : 0;
}

/* ------------------------------------------------------------------ */
/* loan decision                                                        */
/* ------------------------------------------------------------------ */

/* Approve/reject as one write-ahead-log transaction covering the loan,
 * (on approval) the customer's balance and its ledger entry, and the
 * employee's assigned_loans list. Lock order is always loan record ->
 * customer record -> employee record; nothing in the project nests
 * these locks the other way round, so there is no deadlock cycle. */
int employee_decide_loan(Table *loan_t, Table *emp_t, Table *cust_t, Table *txn_t,
                         int employee_id, int loan_id, const char *decision)
{
    int approve = strcmp(decision, LOAN_APPROVED) == 0;
    if (!approve && strcmp(decision, LOAN_REJECTED) != 0)
        return -2;

    Loan old_loan, new_loan;
    off_t loan_off;
    int rc = loan_find(loan_t, loan_id, &old_loan, &loan_off);
    if (rc != 0)
        return rc;
    if (table_lock(loan_t, loan_off, F_WRLCK) < 0)
        return -3;

    off_t cust_off = -1, emp_off = -1;
    Customer old_c, new_c;
    Employee old_e, new_e;
    Transaction tx;
    WalTxn w;
    wal_begin(&w);

    if (table_read(loan_t, loan_off, &old_loan) < 0) { rc = -3; goto out; }
    if (old_loan.loan_id != loan_id) { rc = -1; goto out; }
    if (old_loan.assigned_employee_id != employee_id || strcmp(old_loan.status, LOAN_ASSIGNED) != 0) {
        rc = -2;
        goto out;
    }
    new_loan = old_loan;
    memset(new_loan.status, 0, STATUS_LEN);
    strncpy(new_loan.status, decision, STATUS_LEN - 1);
    wal_put(&w, loan_t, &old_loan, &new_loan);

    if (approve) {
        if (customer_find(cust_t, old_loan.user_id, &old_c, &cust_off) != 0) { rc = -3; cust_off = -1; goto out; }
        if (table_lock(cust_t, cust_off, F_WRLCK) < 0) { rc = -3; cust_off = -1; goto out; }
        if (table_read(cust_t, cust_off, &old_c) < 0 || old_c.user_id != old_loan.user_id) { rc = -3; goto out; }
        if (strcmp(old_c.status, STATUS_ACTIVE) != 0) { rc = -4; goto out; }
        new_c = old_c;
        new_c.balance += old_loan.amount;
        new_c.loan += old_loan.amount;
        if (new_c.balance > MONEY_MAX_TOTAL || new_c.loan > MONEY_MAX_TOTAL) { rc = -2; goto out; }
        if (transaction_new(txn_t, &tx, old_c.user_id, TXN_LOAN_DISBURSED, old_loan.amount,
                            new_c.balance, loan_id) != 0) { rc = -3; goto out; }
        wal_put(&w, cust_t, &old_c, &new_c);
        wal_put(&w, txn_t, NULL, &tx);
    }

    /* The decided loan leaves the employee's waiting list. */
    if (employee_find(emp_t, employee_id, &old_e, &emp_off) == 0 &&
        table_lock(emp_t, emp_off, F_WRLCK) == 0) {
        if (table_read(emp_t, emp_off, &old_e) == 0 && old_e.employee_id == employee_id) {
            new_e = old_e;
            if (mutate_remove_loan(&new_e, &loan_id) == 0)
                wal_put(&w, emp_t, &old_e, &new_e);
        }
    } else {
        emp_off = -1;
    }

    rc = wal_commit(&w);

out:
    if (emp_off >= 0)
        table_unlock(emp_t, emp_off);
    if (cust_off >= 0)
        table_unlock(cust_t, cust_off);
    table_unlock(loan_t, loan_off);
    return rc;
}
