#include "customer.h"
#include "transaction.h"
#include "util.h"
#include "wal.h"

#include <fcntl.h>
#include <string.h>

int customer_find(const Table *t, int user_id, Customer *out, off_t *offset)
{
    return table_find(t, user_id, out, offset);
}

int customer_create(Table *t, Table *txn, const char *first, const char *last,
                    const char *password, money_t opening_balance, Customer *out)
{
    if (opening_balance < 0 || opening_balance > MONEY_MAX_TXN)
        return -2;

    Customer rec;
    memset(&rec, 0, sizeof(rec));
    strncpy(rec.first_name, first, NAME_LEN - 1);
    strncpy(rec.last_name, last, NAME_LEN - 1);
    if (password_hash(password, rec.password) < 0)
        return -3;
    rec.balance = opening_balance;
    rec.loan = 0;
    strncpy(rec.status, STATUS_ACTIVE, STATUS_LEN - 1);
    rec.user_id = table_reserve_id(t);
    if (rec.user_id < 0)
        return -3;

    /* The account and its opening ledger entry appear together or not
     * at all. */
    WalTxn w;
    wal_begin(&w);
    wal_put(&w, t, NULL, &rec);
    if (txn && opening_balance > 0) {
        Transaction tx;
        if (transaction_new(txn, &tx, rec.user_id, TXN_OPENING, opening_balance, opening_balance, 0) != 0)
            return -3;
        wal_put(&w, txn, NULL, &tx);
    }
    int rc = wal_commit(&w);
    if (rc != 0)
        return rc;

    if (out)
        *out = rec;
    return 0;
}

/* ------------------------------------------------------------------ */
/* simple field updates (table_update does find/lock/re-check/write)   */
/* ------------------------------------------------------------------ */

struct pw_ctx { const char *old_pw, *new_pw; };
static int mutate_change_pw(void *vrec, void *vctx)
{
    Customer *rec = vrec;
    struct pw_ctx *ctx = vctx;
    if (!password_verify(ctx->old_pw, rec->password))
        return -2;
    return password_hash(ctx->new_pw, rec->password) == 0 ? 0 : -3;
}

int customer_change_password(Table *t, int user_id, const char *old_pw, const char *new_pw)
{
    struct pw_ctx ctx = { old_pw, new_pw };
    return table_update(t, user_id, mutate_change_pw, &ctx);
}

struct details_ctx { const char *first, *last; };
static int mutate_details(void *vrec, void *vctx)
{
    Customer *rec = vrec;
    struct details_ctx *ctx = vctx;
    memset(rec->first_name, 0, NAME_LEN);
    memset(rec->last_name, 0, NAME_LEN);
    strncpy(rec->first_name, ctx->first, NAME_LEN - 1);
    strncpy(rec->last_name, ctx->last, NAME_LEN - 1);
    return 0;
}

int customer_update_details(Table *t, int user_id, const char *first, const char *last)
{
    struct details_ctx ctx = { first, last };
    return table_update(t, user_id, mutate_details, &ctx);
}

static int mutate_status(void *vrec, void *vctx)
{
    Customer *rec = vrec;
    memset(rec->status, 0, STATUS_LEN);
    strncpy(rec->status, (const char *)vctx, STATUS_LEN - 1);
    return 0;
}

int customer_set_status(Table *t, int user_id, const char *status)
{
    return table_update(t, user_id, mutate_status, (void *)status);
}

int customer_get(const Table *t, int user_id, Customer *out)
{
    off_t offset;
    int rc = customer_find(t, user_id, out, &offset);
    if (rc != 0)
        return rc;

    /* A real read lock, not just the locate-scan above: balance
     * enquiry is the project's canonical "many readers may overlap,
     * but never with an in-flight writer" case. */
    if (table_lock(t, offset, F_RDLCK) < 0)
        return -3;
    rc = table_read(t, offset, out);
    table_unlock(t, offset);
    if (rc < 0)
        return -3;
    return out->user_id == user_id ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* money movements                                                     */
/* ------------------------------------------------------------------ */

/* The one primitive every single-account money operation uses: under a
 * write lock on the customer record, apply (dbal, dloan), check the
 * result is legal, then write the new balance and its ledger entry as
 * one write-ahead-log transaction (both or neither, even across a
 * crash). */
static int apply_delta(Table *cust, Table *txn, int user_id,
                       money_t dbal, money_t dloan,
                       const char *type, money_t amount, int ref_id, int require_active)
{
    off_t offset;
    Customer rec;
    int rc = customer_find(cust, user_id, &rec, &offset);
    if (rc != 0)
        return rc;

    if (table_lock(cust, offset, F_WRLCK) < 0)
        return -3;

    Customer old;
    Transaction tx;
    WalTxn w;
    if (table_read(cust, offset, &old) < 0) { rc = -3; goto out; }
    if (old.user_id != user_id) { rc = -1; goto out; }
    if (require_active && strcmp(old.status, STATUS_ACTIVE) != 0) { rc = CUST_ERR_INACTIVE; goto out; }

    rec = old;
    rec.balance += dbal;
    rec.loan += dloan;
    if (rec.balance < 0 || rec.loan < 0) { rc = -2; goto out; }
    if (rec.balance > MONEY_MAX_TOTAL || rec.loan > MONEY_MAX_TOTAL) { rc = CUST_ERR_LIMIT; goto out; }

    if (transaction_new(txn, &tx, user_id, type, amount, rec.balance, ref_id) != 0) { rc = -3; goto out; }
    wal_begin(&w);
    wal_put(&w, cust, &old, &rec);
    wal_put(&w, txn, NULL, &tx);
    rc = wal_commit(&w);

out:
    table_unlock(cust, offset);
    return rc;
}

int customer_deposit(Table *cust, Table *txn, int user_id, money_t amount)
{
    if (amount <= 0 || amount > MONEY_MAX_TXN)
        return -2;
    return apply_delta(cust, txn, user_id, amount, 0, TXN_DEPOSIT, amount, 0, 1);
}

int customer_withdraw(Table *cust, Table *txn, int user_id, money_t amount)
{
    if (amount <= 0 || amount > MONEY_MAX_TXN)
        return -2;
    return apply_delta(cust, txn, user_id, -amount, 0, TXN_WITHDRAW, amount, 0, 1);
}

int customer_disburse_loan(Table *cust, Table *txn, int user_id, money_t amount, int loan_id)
{
    if (amount <= 0)
        return -2;
    return apply_delta(cust, txn, user_id, amount, amount, TXN_LOAN_DISBURSED, amount, loan_id, 1);
}

int customer_repay_loan(Table *cust, Table *txn, int user_id, money_t amount)
{
    if (amount <= 0 || amount > MONEY_MAX_TXN)
        return -2;
    return apply_delta(cust, txn, user_id, -amount, -amount, TXN_LOAN_REPAYMENT, amount, 0, 1);
}

int customer_transfer(Table *cust, Table *txn, int from_id, int to_id, money_t amount)
{
    if (amount <= 0 || amount > MONEY_MAX_TXN || from_id == to_id)
        return -2;

    off_t from_off, to_off;
    Customer from_rec, to_rec;
    int rc = customer_find(cust, from_id, &from_rec, &from_off);
    if (rc != 0)
        return rc;
    rc = customer_find(cust, to_id, &to_rec, &to_off);
    if (rc != 0)
        return rc;

    /* Always lock in ascending user_id order, regardless of which side
     * is "from" and which is "to", so two transfers crossing in
     * opposite directions can never deadlock on each other's locks. */
    off_t first_off = from_id < to_id ? from_off : to_off;
    off_t second_off = from_id < to_id ? to_off : from_off;

    if (table_lock(cust, first_off, F_WRLCK) < 0)
        return -3;
    if (table_lock(cust, second_off, F_WRLCK) < 0) {
        table_unlock(cust, first_off);
        return -3;
    }

    Customer old_from, old_to;
    rc = -3;
    if (table_read(cust, from_off, &old_from) < 0) goto out;
    if (table_read(cust, to_off, &old_to) < 0) goto out;
    if (old_from.user_id != from_id || old_to.user_id != to_id) { rc = -1; goto out; }
    if (strcmp(old_from.status, STATUS_ACTIVE) != 0 ||
        strcmp(old_to.status, STATUS_ACTIVE) != 0) { rc = CUST_ERR_INACTIVE; goto out; }
    if (old_from.balance < amount) { rc = -2; goto out; }
    if (old_to.balance + amount > MONEY_MAX_TOTAL) { rc = CUST_ERR_LIMIT; goto out; }

    from_rec = old_from;
    to_rec = old_to;
    from_rec.balance -= amount;
    to_rec.balance += amount;

    /* Both balances and both ledger entries as one journaled unit,
     * written while both records are still locked. */
    Transaction out_tx, in_tx;
    if (transaction_new(txn, &out_tx, from_id, TXN_TRANSFER_OUT, amount, from_rec.balance, to_id) != 0 ||
        transaction_new(txn, &in_tx, to_id, TXN_TRANSFER_IN, amount, to_rec.balance, from_id) != 0)
        goto out;
    WalTxn w;
    wal_begin(&w);
    wal_put(&w, cust, &old_from, &from_rec);
    wal_put(&w, cust, &old_to, &to_rec);
    wal_put(&w, txn, NULL, &out_tx);
    wal_put(&w, txn, NULL, &in_tx);
    rc = wal_commit(&w);

out:
    table_unlock(cust, second_off);
    table_unlock(cust, first_off);
    return rc;
}
