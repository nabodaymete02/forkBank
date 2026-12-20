/*
 * customer.h — data access + business rules for data/customers.dat.
 * Used both by the Customer role itself (self-service banking) and, for
 * the read/update/status operations, by Employee/Manager/Admin acting
 * on a customer's record — the file-I/O and locking lives here exactly
 * once either way.
 *
 * Return convention: 0 = success, -1 = not found, -2 = invalid
 * (insufficient funds, wrong password, self-transfer, repaying more
 * than owed), -3 = I/O error (nothing was changed), -4 = account
 * inactive, -5 = would exceed MONEY_MAX_TOTAL, -6 (ERR_UNFINISHED) = the
 * change was journaled but could not be fully applied; recovery will
 * finish it.
 *
 * Every balance change and its Transaction ledger entry are written as
 * one write-ahead-log transaction (wal.h) while the customer record is
 * write-locked — so the balance never changes without its history
 * entry, or the reverse, even if the server crashes in between.
 */
#ifndef CUSTOMER_H
#define CUSTOMER_H

#include "common.h"
#include "store.h"

#define CUST_ERR_INACTIVE -4
#define CUST_ERR_LIMIT    -5

int customer_find(const Table *t, int user_id, Customer *out, off_t *offset);

/* Creates the customer with a hashed copy of `password`. If
 * opening_balance > 0 and `txn` is non-NULL, an "opening" ledger entry
 * is recorded too. */
int customer_create(Table *t, Table *txn, const char *first, const char *last,
                    const char *password, money_t opening_balance, Customer *out);

int customer_change_password(Table *t, int user_id, const char *old_pw, const char *new_pw);
int customer_update_details(Table *t, int user_id, const char *first, const char *last);

/* Manager activate/deactivate; also used by Admin's "delete customer"
 * (a soft delete: status -> inactive). */
int customer_set_status(Table *t, int user_id, const char *status);

/* Consistent snapshot of the record, read under F_RDLCK. */
int customer_get(const Table *t, int user_id, Customer *out);

int customer_deposit(Table *cust, Table *txn, int user_id, money_t amount);
int customer_withdraw(Table *cust, Table *txn, int user_id, money_t amount);
int customer_transfer(Table *cust, Table *txn, int from_id, int to_id, money_t amount);

/* Loan side: disbursal credits balance (spendable) and loan (owed);
 * repayment debits both. (Approving a loan doesn't call
 * customer_disburse_loan: employee_decide_loan journals the loan, the
 * customer and the ledger entry as one unit.) */
int customer_disburse_loan(Table *cust, Table *txn, int user_id, money_t amount, int loan_id);
int customer_repay_loan(Table *cust, Table *txn, int user_id, money_t amount);

#endif /* CUSTOMER_H */
