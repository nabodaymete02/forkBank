/*
 * manager.h — data access for data/managers.dat, plus the Manager
 * role's operations that reach into Customer/Employee/Loan/Feedback.
 *
 * Return convention: 0 = success, -1 = not found, -2 = invalid
 * (employee inactive, employee's assigned-loan list is full, loan not
 * pending, feedback already reviewed, wrong password), -3 = I/O error
 * (nothing changed), -6 (ERR_UNFINISHED) = journaled but not fully
 * applied; recovery will finish it.
 */
#ifndef MANAGER_H
#define MANAGER_H

#include "common.h"
#include "customer.h"
#include "employee.h"
#include "feedback.h"
#include "loan.h"
#include "store.h"

int manager_find(const Table *t, int manager_id, Manager *out, off_t *offset);
int manager_create(Table *t, const char *first, const char *last,
                   const char *password, Manager *out);
int manager_create_hashed(Table *t, const char *first, const char *last,
                          const char *hash, Manager *out);
/* Structural removal — used by demote and to roll back a promote. */
int manager_remove(Table *t, int manager_id, Manager *out);

int manager_change_password(Table *t, int manager_id, const char *old_pw, const char *new_pw);

/* status must be STATUS_ACTIVE or STATUS_INACTIVE. */
int manager_set_customer_status(Table *cust_t, int customer_id, const char *status);

/* Assigns a pending loan to an active employee: the loan's status and the
 * employee's list are changed together in one journaled transaction under
 * both records' locks, so the two sides always agree (also across a crash)
 * and a concurrent employee deletion can't leave the loan assigned to an
 * inactive employee. -2 if the loan isn't pending, the employee is
 * inactive, or their list is full. */
int manager_assign_loan_to_employee(Table *loan_t, Table *emp_t, int loan_id, int employee_id);

int manager_review_feedback(Table *fb_t, int feedback_id);

typedef struct {
    int     customers_active, customers_inactive;
    money_t total_deposits;      /* sum of all balances */
    money_t total_outstanding;   /* sum of all loan principal owed */
    int     loans_by_status[4];  /* pending, assigned, approved, rejected */
    money_t loan_amount_by_status[4];
    int     employees_active, employees_inactive;
    int     feedback_pending, feedback_reviewed;
} BankReport;

int manager_bank_report(const Table *cust_t, const Table *loan_t, const Table *emp_t,
                        const Table *fb_t, BankReport *out);

#endif /* MANAGER_H */
