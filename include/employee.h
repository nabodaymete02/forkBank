/*
 * employee.h — data access + business rules for data/employees.dat,
 * plus the Employee role's operations that reach into Customer/Loan/
 * Transaction (add_customer, process a loan, view a passbook).
 *
 * Return convention: 0 = success, -1 = not found, -2 = invalid
 * (inactive, wrong loan state, loan not owned by this employee, wrong
 * password, assigned-loan list full), -3 = I/O error (nothing changed),
 * -4 = the loan's customer account is inactive, -6 (ERR_UNFINISHED) =
 * journaled but not fully applied; recovery will finish it.
 */
#ifndef EMPLOYEE_H
#define EMPLOYEE_H

#include "common.h"
#include "customer.h"
#include "loan.h"
#include "store.h"
#include "transaction.h"

int employee_find(const Table *t, int employee_id, Employee *out, off_t *offset);

/* Create with a plaintext password (hashed here)... */
int employee_create(Table *t, const char *first, const char *last,
                    const char *password, Employee *out);
/* ...or with an already-hashed one (promote/demote moves a person
 * between files and must keep their existing password). */
int employee_create_hashed(Table *t, const char *first, const char *last,
                           const char *hash, Employee *out);

int employee_change_password(Table *t, int employee_id, const char *old_pw, const char *new_pw);
int employee_update_details(Table *t, int employee_id, const char *first, const char *last);

/* Soft delete: status -> inactive. Also empties assigned_loans[]. */
int employee_set_status(Table *t, int employee_id, const char *status);

/* Structural removal (table_remove_id); used by promote and to roll
 * back a demote. */
int employee_remove(Table *t, int employee_id, Employee *out);

/* Employee action: create a new customer with an opening balance. */
int employee_add_customer(Table *cust_t, Table *txn_t, const char *first, const char *last,
                          const char *password, money_t opening_balance, Customer *out);

int employee_get_assigned_loans(const Table *loan_t, int employee_id, Loan *out_arr, int max,
                                int *count, int *total);

/* Employee action: approve/reject a loan assigned to them. The loan's
 * new status, the payout (customer balance + loan_disbursed ledger
 * entry) and the employee's assigned list are written as one
 * write-ahead-log transaction, under locks on all three records: they
 * all change, or (customer inactive, I/O error, crash) none do. */
int employee_decide_loan(Table *loan_t, Table *emp_t, Table *cust_t, Table *txn_t,
                         int employee_id, int loan_id, const char *decision);

#endif /* EMPLOYEE_H */
