/*
 * admin.h — data access for data/admins.dat, plus the Admin role's
 * operations on Employee/Customer/Manager records.
 *
 * Return convention: 0 = success, -1 = not found, -2 = invalid
 * (employee not active, wrong password), -3 = I/O error (nothing
 * changed), -6 (ERR_UNFINISHED) = journaled but not fully applied;
 * recovery will finish it.
 */
#ifndef ADMIN_H
#define ADMIN_H

#include "common.h"
#include "customer.h"
#include "employee.h"
#include "manager.h"
#include "store.h"

int admin_find(const Table *t, int admin_id, Admin *out, off_t *offset);
int admin_create(Table *t, const char *first, const char *last, const char *password, Admin *out);
int admin_change_password(Table *t, int admin_id, const char *old_pw, const char *new_pw);

int admin_add_employee(Table *emp_t, const char *first, const char *last,
                       const char *password, Employee *out);
int admin_add_manager(Table *mgr_t, const char *first, const char *last,
                      const char *password, Manager *out);

/* Soft delete (status -> inactive). Any loans the employee hadn't
 * decided yet go back to the pending queue; *loans_returned says how
 * many (may be NULL). */
int admin_delete_employee(Table *emp_t, Table *loan_t, int employee_id, int *loans_returned);
int admin_delete_customer(Table *cust_t, int customer_id);

int admin_update_employee_details(Table *emp_t, int employee_id, const char *first, const char *last);
int admin_update_customer_details(Table *cust_t, int customer_id, const char *first, const char *last);

/* Manage user roles: an employee <-> manager record move, same name
 * and password, fresh id. The move (create in one file + remove from
 * the other) is one write-ahead-log transaction, so a crash can never
 * leave the person in both files or in neither. After a promote, the
 * employee's undecided loans go back to the pending queue (finished by
 * startup reconciliation if the server crashes part way). */
int admin_promote_to_manager(Table *emp_t, Table *mgr_t, Table *loan_t, int employee_id,
                             Manager *out, int *loans_returned);
int admin_demote_to_employee(Table *mgr_t, Table *emp_t, int manager_id, Employee *out);

#endif /* ADMIN_H */
