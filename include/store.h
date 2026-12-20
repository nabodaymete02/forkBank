/*
 * store.h — generic flat-file record store. Every entity in this project
 * (Admin, Manager, Employee, Customer, Loan, Feedback, Transaction) is a
 * file of fixed-size records, so this one module implements the
 * file-management and record-locking primitives exactly once, built only
 * on open()/pread()/pwrite()/lseek()/ftruncate()/fcntl()/fsync() — no
 * library buffered I/O (fopen/fread/fwrite) anywhere. Every entity
 * module (customer.c, employee.c, loan.c, ...) is a thin, typed wrapper
 * around a Table.
 *
 * Locking policy:
 *   - A record's *current* byte offset is whatever table_find() reports
 *     it as "right now" — offsets are stable across writes, but
 *     table_remove() can move the file's last record into a freed slot,
 *     so callers re-locate a record by its id before every operation
 *     rather than caching an offset across a whole client session.
 *   - Read-only access takes F_RDLCK (many readers may hold it at once).
 *   - Mutating access takes F_WRLCK (exclusive), held for the full
 *     read-modify-write, released only after the write is fsync()'d
 *     (durability).
 *   - F_SETLKW (blocking) is used everywhere: a session that can't get
 *     a lock right away simply waits its turn instead of failing.
 *   - Structural changes (append a new record, remove one) take a
 *     whole-file lock for the duration of the operation.
 *
 * Why "find by id" doesn't itself take a lock: every id field is
 * assigned once at table_append() time and never written again, so a
 * concurrent writer can never make an unlocked scan misread *which*
 * record an id belongs to. What can go stale is the offset, if
 * table_remove() moves records between "found at X" and "locked X" —
 * so every mutation re-reads the record under its lock and re-checks
 * the id (table_update() does this for you), turning that race into a
 * clean "not found" instead of a corrupted write.
 *
 * Id allocation: each table keeps a high-water mark in a small sidecar
 * file (<path>.seq). New ids are always greater than every id ever
 * handed out, even after table_remove() deletes the record that held
 * the highest one — so an id is never reused, and nothing that still
 * refers to an old id (a loan's assigned_employee_id, an audit-log
 * line) can silently start pointing at a different person.
 */
#ifndef STORE_H
#define STORE_H

#include <sys/types.h>
#include <stddef.h>

#define TABLE_NAME_LEN 32

typedef struct {
    int    fd;
    int    seq_fd;     /* <path>.seq: highest id ever issued */
    size_t rec_size;
    size_t id_offset;  /* byte offset of the int id field within a record */
    char   name[TABLE_NAME_LEN]; /* file's base name, e.g. "customers.dat" —
                                    how the write-ahead log (wal.h) names it */
} Table;

/* Open `path` (and its .seq sidecar) for read/write, creating them
 * (mode 0644) if missing. Returns 0 on success, -1 on error. */
int table_open(Table *t, const char *path, size_t rec_size, size_t id_offset);
int table_close(Table *t);

/* 0 if the file length is a whole number of records, -1 otherwise
 * (typically: a data file written by an older build with a different
 * record layout). */
int table_check_layout(const Table *t);

/* Byte-range lock covering one record at file offset `offset`.
 * `type` is F_RDLCK or F_WRLCK. Blocks until granted. */
int table_lock(const Table *t, off_t offset, short type);
int table_unlock(const Table *t, off_t offset);

/* Whole-file lock (offset 0, length 0 — fcntl()'s "to end of file,
 * however long it grows", which also covers structural changes). */
int table_lock_file(const Table *t, short type);
int table_unlock_file(const Table *t);

/* Read/write exactly one record at `offset` (no locking — caller must
 * hold the appropriate lock on that region first). table_write() calls
 * fsync() before returning, so a successful return means the record is
 * durable on disk. */
int table_read(const Table *t, off_t offset, void *out);
int table_write(const Table *t, off_t offset, const void *rec);

/* Scan-by-position iterator: pass *cursor = 0 on the first call, then
 * feed the same variable back in. Fills *out and advances *cursor.
 * Returns 1 (record read), 0 (end of file), -1 (I/O error). A trailing
 * partial record - one another process is part way through appending, as
 * seen by a reader that holds no lock - counts as end of file. */
int table_scan(const Table *t, off_t *cursor, void *out);

/* Find the record whose id field == id. Tries offset (id-1)*rec_size
 * first — the right answer for any table that has never had a record
 * removed — and falls back to a full scan otherwise. Fills *out and
 * (if non-NULL) *offset. Returns 0, -1 (not found) or -3 (I/O error). */
int table_find(const Table *t, int id, void *out, off_t *offset);

/* Locked read-modify-write of the record with this id: find it, take
 * F_WRLCK on it, re-read, re-check the id, call fn(rec, ctx), and if fn
 * returns 0 write the record back (fsync'd) before unlocking. Returns
 * 0, -1 (not found), -3 (I/O), or fn's own non-zero result (in which
 * case nothing is written). */
typedef int (*table_mutate_fn)(void *rec, void *ctx);
int table_update(Table *t, int id, table_mutate_fn fn, void *ctx);

/* Append `rec` (exactly t->rec_size bytes) to the end of the file.
 * Takes its own whole-file write lock for "allocate next id, write id
 * into *rec, write at end, fsync, bump .seq" so two concurrent sessions
 * can't interleave or hand out the same id. Returns the new id, or -1. */
int table_append(Table *t, void *rec);

/* Remove the record at `offset`: takes a whole-file write lock, moves
 * the file's last record into the freed slot (unless it *is* the last
 * record), then ftruncate()s the file shorter by one record. Used
 * where a record must move between two different entity files
 * (promote/demote) rather than being soft-deleted in place. */
int table_remove(Table *t, off_t offset);

/* Locate by id and table_remove() it; *out gets the removed record. */
int table_remove_id(Table *t, int id, void *out);

/* ---- building blocks for the write-ahead log (wal.c) ---- */

/* Allocate the next id without writing a record yet (bumps .seq under
 * the whole-file lock). The record is written later by table_put(), so
 * its id can be put in the journal *before* any data file changes. */
int table_reserve_id(Table *t);

/* Make the record with rec's id hold exactly these bytes: overwrite it
 * in place if it exists (caller must already hold its F_WRLCK), else
 * append it (takes the whole-file lock — so the caller must hold no
 * record lock in this same file). Idempotent. Returns 0 or -3. */
int table_put(Table *t, const void *rec);

/* Same, for a caller that ALREADY holds the whole-file write lock
 * (table_lock_file): they take no lock of their own. This matters
 * because unlocking a file releases every lock the process holds in it,
 * so a function that locks and unlocks internally would silently drop
 * the caller's lock. Used to keep one file locked across a whole
 * journaled operation (see wal_hold_file). */
int table_reserve_id_locked(Table *t);
int table_put_locked(Table *t, const void *rec);
int table_remove_id_locked(Table *t, int id, void *out);

/* Conditional versions used when recovering the journal of a process
 * that died while the server kept running, done under the whole-file
 * write lock. They change the record only if it is still in the state
 * the journal expects; *result is 1 = applied, 0 = already in the
 * target state, -1 = someone else changed it (left alone).
 *   table_put_if:  expected == NULL means "should not exist yet".
 *   table_remove_if: removes id only if it currently equals expected. */
int table_put_if(Table *t, const void *rec, const void *expected, int *result);
int table_remove_if(Table *t, int id, const void *expected, int *result);

#endif /* STORE_H */
