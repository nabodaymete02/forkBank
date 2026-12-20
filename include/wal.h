/*
 * wal.h — a small write-ahead log (journal) that makes operations
 * spanning several records or files crash-safe.
 *
 * How an operation uses it (the caller already holds the write locks on
 * every existing record it is about to change):
 *
 *     WalTxn w;
 *     wal_begin(&w);
 *     wal_put(&w, &customers, &old_cust, &new_cust);   // change a record
 *     wal_put(&w, &transactions, NULL, &new_txn);       // add one (id reserved)
 *     wal_delete(&w, &employees, &old_emp);             // remove one
 *     rc = wal_commit(&w);
 *
 * wal_commit() does three things, in this order:
 *   1. writes every intended change (the record's old and new bytes) to
 *      this process's journal file, data/journal/<pid>.wal, with a
 *      checksum, and fsync()s it — the "commit point";
 *   2. applies the changes to the data files;
 *   3. empties the journal.
 *
 * So after a crash a journal is either torn/empty (the crash came before
 * the commit point: no data file was touched, the operation simply
 * didn't happen) or complete (the crash came after it: recovery applies
 * every change again — each one says "record #id should now hold these
 * bytes", so re-applying is harmless). Either way, the operation happens
 * entirely or not at all.
 *
 * Recovery runs in two situations:
 *   - Server start (wal_recover_all, strict = 0): nothing else is
 *     running, every journal belongs to a process from before the
 *     crash, and its changes are applied unconditionally.
 *   - A child process died while the server kept running (e.g. kill -9;
 *     the parent calls wal_recover_file, strict = 1). The kernel has
 *     already released the dead process's locks, so another session may
 *     have touched those records since. Each change is therefore applied
 *     only if the record still holds the journal's "before" bytes;
 *     records that were changed by someone else are left alone and
 *     reported through the callback.
 */
#ifndef WAL_H
#define WAL_H

#include "store.h"

#include <stddef.h>

#define WAL_MAX_OPS  8
#define WAL_MAX_HELD 2
#define WAL_MAX_REC 1024
#define WAL_DIR     "data/journal"

typedef struct {
    int    is_delete;
    int    has_before;
    Table *table;
    int    id;
    unsigned char before[WAL_MAX_REC];
    unsigned char after[WAL_MAX_REC];
} WalOp;

typedef struct {
    int    n;
    WalOp  ops[WAL_MAX_OPS];
    int    nheld;
    Table *held[WAL_MAX_HELD];
} WalTxn;

void wal_begin(WalTxn *w);

/* Declare that the caller holds the whole-file write lock on `t` for the
 * whole of this operation (it took it with table_lock_file() before
 * wal_begin and releases it after wal_commit). Changes to that table are
 * then applied without taking or releasing the lock again - otherwise
 * the "unlock" inside an append or removal would drop the caller's lock
 * half way through. Needed when a record moves between two files
 * (promote/demote): both files are locked, in the same order everywhere,
 * so two such operations can never wait for each other. */
void wal_hold_file(WalTxn *w, Table *t);

/* Record that `after` should be stored (its id field says where).
 * `before` is the record's current bytes, or NULL if it is new (its id
 * must already be reserved with table_reserve_id()). Returns 0 or -1. */
int wal_put(WalTxn *w, Table *t, const void *before, const void *after);

/* Record that the record `before` (its current bytes) should be removed. */
int wal_delete(WalTxn *w, Table *t, const void *before);

/* Journal, apply, clear. Returns:
 *    0              done;
 *   -3              I/O error BEFORE the commit point: nothing was changed
 *                   (also returned once the process refuses further work,
 *                   see below);
 *   ERR_UNFINISHED  the journal is on disk but applying it failed part way:
 *                   the operation is NOT lost - the journal is kept and
 *                   recovery will finish it - but it is not complete yet,
 *                   so callers must not report "nothing was changed". This
 *                   process then refuses further journaled operations so
 *                   the journal is never overwritten. */
int wal_commit(WalTxn *w);

/* Delete this process's (empty) journal file; call before exiting. */
void wal_close(void);

/* Called for every change recovery could not apply safely. */
typedef void (*wal_report_fn)(const char *table, int id, void *arg);

/* Recover one journal file using `tables` to resolve table names, then
 * delete it. Returns the number of changes applied, or -1 on error. */
int wal_recover_file(const char *path, Table **tables, int ntables, int strict,
                     wal_report_fn report, void *arg);

/* Server start: recover every journal in WAL_DIR (strict = 0). Returns
 * the number of journals that held a committed operation. */
int wal_recover_all(Table **tables, int ntables, wal_report_fn report, void *arg);

#endif /* WAL_H */
