#include "admin.h"
#include "util.h"
#include "wal.h"

#include <fcntl.h>
#include <string.h>

int admin_find(const Table *t, int admin_id, Admin *out, off_t *offset)
{
    return table_find(t, admin_id, out, offset);
}

int admin_create(Table *t, const char *first, const char *last, const char *password, Admin *out)
{
    Admin rec;
    memset(&rec, 0, sizeof(rec));
    strncpy(rec.first_name, first, NAME_LEN - 1);
    strncpy(rec.last_name, last, NAME_LEN - 1);
    if (password_hash(password, rec.password) < 0)
        return -3;
    if (table_append(t, &rec) < 0)
        return -3;
    if (out)
        *out = rec;
    return 0;
}

struct pw_ctx { const char *old_pw, *new_pw; };
static int mutate_change_pw(void *vrec, void *vctx)
{
    Admin *rec = vrec;
    struct pw_ctx *ctx = vctx;
    if (!password_verify(ctx->old_pw, rec->password))
        return -2;
    return password_hash(ctx->new_pw, rec->password) == 0 ? 0 : -3;
}

int admin_change_password(Table *t, int admin_id, const char *old_pw, const char *new_pw)
{
    struct pw_ctx ctx = { old_pw, new_pw };
    return table_update(t, admin_id, mutate_change_pw, &ctx);
}

int admin_add_employee(Table *emp_t, const char *first, const char *last,
                       const char *password, Employee *out)
{
    return employee_create(emp_t, first, last, password, out);
}

int admin_add_manager(Table *mgr_t, const char *first, const char *last,
                      const char *password, Manager *out)
{
    return manager_create(mgr_t, first, last, password, out);
}

int admin_delete_employee(Table *emp_t, Table *loan_t, int employee_id, int *loans_returned)
{
    /* Inactive first: from here on manager_assign_loan_to_employee()
     * refuses this employee (it checks under the employee's lock), so no
     * new loan can slip in while we sweep. */
    int rc = employee_set_status(emp_t, employee_id, STATUS_INACTIVE);
    if (rc != 0)
        return rc;
    return loan_unassign_all(loan_t, employee_id, loans_returned) < 0 ? -3 : 0;
}

int admin_delete_customer(Table *cust_t, int customer_id)
{
    return customer_set_status(cust_t, customer_id, STATUS_INACTIVE);
}

int admin_update_employee_details(Table *emp_t, int employee_id, const char *first, const char *last)
{
    return employee_update_details(emp_t, employee_id, first, last);
}

int admin_update_customer_details(Table *cust_t, int customer_id, const char *first, const char *last)
{
    return customer_update_details(cust_t, customer_id, first, last);
}

/* Promote: the employee record leaves employees.dat and an equivalent
 * manager record appears in managers.dat as ONE write-ahead-log
 * transaction - after a crash the person is in exactly one of the two
 * files, never both or neither.
 *
 * Both files are write-locked for the whole operation, ALWAYS in the
 * order employees -> managers (demote does the same), and the journal
 * applies its changes without touching those locks (wal_hold_file).
 * Locking a single record here and then needing the whole file while
 * another promote held a different record of the same file made two
 * simultaneous promotes wait for each other; one fixed order for the two
 * files rules out any such cycle. */
int admin_promote_to_manager(Table *emp_t, Table *mgr_t, Table *loan_t, int employee_id,
                             Manager *out, int *loans_returned)
{
    if (table_lock_file(emp_t, F_WRLCK) < 0)
        return -3;
    if (table_lock_file(mgr_t, F_WRLCK) < 0) {
        table_unlock_file(emp_t);
        return -3;
    }

    Employee emp;
    Manager mgr;
    int rc = employee_find(emp_t, employee_id, &emp, NULL);
    if (rc == 0 && strcmp(emp.status, STATUS_ACTIVE) != 0)
        rc = -2;
    if (rc == 0) {
        memset(&mgr, 0, sizeof(mgr));
        memcpy(mgr.first_name, emp.first_name, NAME_LEN);
        memcpy(mgr.last_name, emp.last_name, NAME_LEN);
        memcpy(mgr.password, emp.password, HASH_LEN);
        mgr.manager_id = table_reserve_id_locked(mgr_t);
        if (mgr.manager_id < 0) {
            rc = -3;
        } else {
            WalTxn w;
            wal_begin(&w);
            wal_hold_file(&w, emp_t);
            wal_hold_file(&w, mgr_t);
            wal_put(&w, mgr_t, NULL, &mgr);
            wal_delete(&w, emp_t, &emp);
            rc = wal_commit(&w);
        }
    }
    table_unlock_file(mgr_t);
    table_unlock_file(emp_t);
    if (rc != 0)
        return rc;

    /* The employee no longer exists, so no new loan can be assigned to
     * them; hand their undecided loans back to the pending queue. If we
     * crash part way, startup reconciliation (bank_init) finishes it. */
    if (loan_unassign_all(loan_t, employee_id, loans_returned) < 0 && loans_returned)
        *loans_returned = 0;
    if (out)
        *out = mgr;
    return 0;
}

/* Demote: the mirror image, also one journaled transaction, with the
 * files locked in the same order (employees, then managers). */
int admin_demote_to_employee(Table *mgr_t, Table *emp_t, int manager_id, Employee *out)
{
    if (table_lock_file(emp_t, F_WRLCK) < 0)
        return -3;
    if (table_lock_file(mgr_t, F_WRLCK) < 0) {
        table_unlock_file(emp_t);
        return -3;
    }

    Manager mgr;
    Employee emp;
    int rc = manager_find(mgr_t, manager_id, &mgr, NULL);
    if (rc == 0) {
        memset(&emp, 0, sizeof(emp));
        memcpy(emp.first_name, mgr.first_name, NAME_LEN);
        memcpy(emp.last_name, mgr.last_name, NAME_LEN);
        memcpy(emp.password, mgr.password, HASH_LEN);
        strncpy(emp.status, STATUS_ACTIVE, STATUS_LEN - 1);
        emp.employee_id = table_reserve_id_locked(emp_t);
        if (emp.employee_id < 0) {
            rc = -3;
        } else {
            WalTxn w;
            wal_begin(&w);
            wal_hold_file(&w, emp_t);
            wal_hold_file(&w, mgr_t);
            wal_put(&w, emp_t, NULL, &emp);
            wal_delete(&w, mgr_t, &mgr);
            rc = wal_commit(&w);
        }
    }
    table_unlock_file(mgr_t);
    table_unlock_file(emp_t);
    if (rc != 0)
        return rc;
    if (out)
        *out = emp;
    return 0;
}
