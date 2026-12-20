/*
 * transaction.h — data access for data/transactions.dat, the structured
 * ledger behind "View Transaction History" / the employee passbook
 * view. Distinct from data/audit.log (free-text, every action, written
 * by the logger thread — see bank.h) — this file only ever gets money
 * movements, keyed by customer. Append-only: nothing here is ever
 * modified or removed.
 */
#ifndef TRANSACTION_H
#define TRANSACTION_H

#include "common.h"
#include "store.h"

/* Fills *out with a new ledger entry stamped with the current time and
 * a freshly reserved id, *without* writing it: the caller adds it to a
 * write-ahead-log transaction (wal.h) together with the balance change
 * it documents, so the two are written all-or-nothing. Returns 0 or -3. */
int transaction_new(Table *t, Transaction *out, int customer_id, const char *type,
                    money_t amount, money_t balance_after, int ref_id);

/* Lists a customer's transactions whose date (YYYY-MM-DD) is within
 * [from, to] — either bound may be "" for "no limit". Keeps the *most
 * recent* `max` matches (oldest first in out_arr) and reports the total
 * number of matches in *total, so a caller can say "showing the last 40
 * of 312". */
int transaction_list_by_customer(const Table *t, int customer_id,
                                 const char *from, const char *to,
                                 Transaction *out_arr, int max, int *count, int *total);

#endif /* TRANSACTION_H */
