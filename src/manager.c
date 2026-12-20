#include "manager.h"
#include "util.h"
#include "wal.h"

#include <fcntl.h>
#include <string.h>

int manager_find(const Table *t, int manager_id, Manager *out, off_t *offset)
{
    return table_find(t, manager_id, out, offset);
}

int manager_create_hashed(Table *t, const char *first, const char *last,
                          const char *hash, Manager *out)
{
    Manager rec;
    memset(&rec, 0, sizeof(rec));
    strncpy(rec.first_name, first, NAME_LEN - 1);
    strncpy(rec.last_name, last, NAME_LEN - 1);
    strncpy(rec.password, hash, HASH_LEN - 1);

    if (table_append(t, &rec) < 0)
        return -3;
    if (out)
        *out = rec;
    return 0;
}

int manager_create(Table *t, const char *first, const char *last,
                   const char *password, Manager *out)
{
    char hash[HASH_LEN];
    if (password_hash(password, hash) < 0)
        return -3;
    return manager_create_hashed(t, first, last, hash, out);
}

int manager_remove(Table *t, int manager_id, Manager *out)
{
    Manager tmp;
    return table_remove_id(t, manager_id, out ? out : &tmp);
}

struct pw_ctx { const char *old_pw, *new_pw; };
static int mutate_change_pw(void *vrec, void *vctx)
{
    Manager *rec = vrec;
    struct pw_ctx *ctx = vctx;
    if (!password_verify(ctx->old_pw, rec->password))
        return -2;
    return password_hash(ctx->new_pw, rec->password) == 0 ? 0 : -3;
}

int manager_change_password(Table *t, int manager_id, const char *old_pw, const char *new_pw)
{
    struct pw_ctx ctx = { old_pw, new_pw };
    return table_update(t, manager_id, mutate_change_pw, &ctx);
}

int manager_set_customer_status(Table *cust_t, int customer_id, const char *status)
{
    return customer_set_status(cust_t, customer_id, status);
}

/* The loan's new status and the employee's waiting list change as ONE
 * journaled transaction, with both records locked (loan first, then
 * employee - the same order employee_decide_loan uses). "Employee is
 * active" is checked under the employee's lock, so it cannot race with
 * admin_delete_employee: either the loan is assigned before the employee
 * is deactivated (and that deletion's sweep then returns it to pending),
 * or the assignment is refused. */
int manager_assign_loan_to_employee(Table *loan_t, Table *emp_t, int loan_id, int employee_id)
{
    Loan old_l, new_l;
    Employee old_e, new_e;
    off_t loan_off, emp_off;

    int rc = loan_find(loan_t, loan_id, &old_l, &loan_off);
    if (rc != 0)
        return rc;
    rc = employee_find(emp_t, employee_id, &old_e, &emp_off);
    if (rc != 0)
        return rc;

    if (table_lock(loan_t, loan_off, F_WRLCK) < 0)
        return -3;
    if (table_lock(emp_t, emp_off, F_WRLCK) < 0) {
        table_unlock(loan_t, loan_off);
        return -3;
    }

    rc = -3;
    if (table_read(loan_t, loan_off, &old_l) < 0 || table_read(emp_t, emp_off, &old_e) < 0)
        goto out;
    if (old_l.loan_id != loan_id || old_e.employee_id != employee_id) {
        rc = -1; /* moved by a concurrent removal */
        goto out;
    }
    if (strcmp(old_l.status, LOAN_PENDING) != 0 || strcmp(old_e.status, STATUS_ACTIVE) != 0 ||
        old_e.loan_count >= MAX_ASSIGNED_LOANS) {
        rc = -2;
        goto out;
    }

    new_l = old_l;
    new_l.assigned_employee_id = employee_id;
    memset(new_l.status, 0, STATUS_LEN);
    strncpy(new_l.status, LOAN_ASSIGNED, STATUS_LEN - 1);
    new_e = old_e;
    new_e.assigned_loans[new_e.loan_count++] = loan_id;

    WalTxn w;
    wal_begin(&w);
    wal_put(&w, loan_t, &old_l, &new_l);
    wal_put(&w, emp_t, &old_e, &new_e);
    rc = wal_commit(&w);

out:
    table_unlock(emp_t, emp_off);
    table_unlock(loan_t, loan_off);
    return rc;
}

int manager_review_feedback(Table *fb_t, int feedback_id)
{
    return feedback_mark_reviewed(fb_t, feedback_id);
}

static int loan_status_index(const char *s)
{
    if (strcmp(s, LOAN_PENDING) == 0) return 0;
    if (strcmp(s, LOAN_ASSIGNED) == 0) return 1;
    if (strcmp(s, LOAN_APPROVED) == 0) return 2;
    if (strcmp(s, LOAN_REJECTED) == 0) return 3;
    return -1;
}

int manager_bank_report(const Table *cust_t, const Table *loan_t, const Table *emp_t,
                        const Table *fb_t, BankReport *out)
{
    memset(out, 0, sizeof(*out));
    off_t cursor;
    int rc;

    /* A whole-file read lock gives a consistent snapshot of the
     * customer totals: no deposit/transfer can be half-applied while
     * we're summing (writers wait, other readers don't). */
    if (table_lock_file(cust_t, F_RDLCK) < 0)
        return -3;
    Customer c;
    cursor = 0;
    while ((rc = table_scan(cust_t, &cursor, &c)) == 1) {
        if (strcmp(c.status, STATUS_ACTIVE) == 0)
            out->customers_active++;
        else
            out->customers_inactive++;
        out->total_deposits += c.balance;
        out->total_outstanding += c.loan;
    }
    table_unlock_file(cust_t);
    if (rc < 0)
        return -3;

    Loan l;
    cursor = 0;
    while ((rc = table_scan(loan_t, &cursor, &l)) == 1) {
        int i = loan_status_index(l.status);
        if (i >= 0) {
            out->loans_by_status[i]++;
            out->loan_amount_by_status[i] += l.amount;
        }
    }
    if (rc < 0)
        return -3;

    Employee e;
    cursor = 0;
    while ((rc = table_scan(emp_t, &cursor, &e)) == 1) {
        if (strcmp(e.status, STATUS_ACTIVE) == 0)
            out->employees_active++;
        else
            out->employees_inactive++;
    }
    if (rc < 0)
        return -3;

    Feedback f;
    cursor = 0;
    while ((rc = table_scan(fb_t, &cursor, &f)) == 1) {
        if (strcmp(f.status, FEEDBACK_PENDING) == 0)
            out->feedback_pending++;
        else
            out->feedback_reviewed++;
    }
    return rc < 0 ? -3 : 0;
}
