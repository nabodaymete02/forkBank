/*
 * loan.h — data access for data/loans.dat. Pure single-entity
 * operations; cross-entity effects (crediting a customer's balance
 * when a loan is approved, recording it on the employee's
 * assigned_loans list) are coordinated by the calling role module
 * (manager.c / employee.c), not here.
 *
 * Return convention: 0 = success, -1 = not found, -2 = invalid state
 * for the requested transition, -3 = I/O error.
 */
#ifndef LOAN_H
#define LOAN_H

#include "common.h"
#include "store.h"

/* Create a new loan application (status = pending, unassigned). */
int loan_apply(Table *t, int user_id, money_t amount, Loan *out);

int loan_find(const Table *t, int loan_id, Loan *out, off_t *offset);

/* List helpers. Each fills up to `max` matches into out_arr, sets
 * *count to how many were stored and, if `total` is non-NULL, *total
 * to how many matched in all. */
int loan_list_by_user(const Table *t, int user_id, Loan *out_arr, int max, int *count, int *total);
int loan_list_by_status(const Table *t, const char *status, Loan *out_arr, int max, int *count, int *total);
int loan_list_by_employee(const Table *t, int employee_id, Loan *out_arr, int max, int *count, int *total);

/* Manager action: a pending loan -> assigned to employee_id.
 * -2 if the loan isn't currently pending. */
int loan_assign(Table *t, int loan_id, int employee_id);

/* Undo of loan_assign(): an assigned loan owned by employee_id ->
 * pending, unassigned. -2 if it isn't in that state. */
int loan_unassign(Table *t, int loan_id, int employee_id);

/* Return every still-undecided loan assigned to employee_id to the
 * pending queue (used when that employee is deleted or promoted, so
 * their loans aren't stranded). *moved = how many were returned. */
int loan_unassign_all(Table *t, int employee_id, int *moved);

#endif /* LOAN_H */
