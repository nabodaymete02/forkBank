#include "store.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int table_open(Table *t, const char *path, size_t rec_size, size_t id_offset)
{
    char seq_path[512];
    snprintf(seq_path, sizeof(seq_path), "%s.seq", path);

    int fd = open(path, O_CREAT | O_RDWR, 0644);
    if (fd < 0)
        return -1;
    int seq_fd = open(seq_path, O_CREAT | O_RDWR, 0644);
    if (seq_fd < 0) {
        close(fd);
        return -1;
    }
    t->fd = fd;
    t->seq_fd = seq_fd;
    t->rec_size = rec_size;
    t->id_offset = id_offset;
    const char *base = strrchr(path, '/');
    snprintf(t->name, sizeof(t->name), "%s", base ? base + 1 : path);
    return 0;
}

int table_close(Table *t)
{
    int rc = 0;
    if (t->fd >= 0)
        rc = close(t->fd);
    if (t->seq_fd >= 0)
        close(t->seq_fd);
    t->fd = t->seq_fd = -1;
    return rc;
}

int table_check_layout(const Table *t)
{
    struct stat st;
    if (fstat(t->fd, &st) < 0)
        return -1;
    return (st.st_size % (off_t)t->rec_size) == 0 ? 0 : -1;
}

static int lock_region(int fd, short type, off_t offset, off_t len)
{
    struct flock fl;
    memset(&fl, 0, sizeof(fl));
    fl.l_type = type;
    fl.l_whence = SEEK_SET;
    fl.l_start = offset;
    fl.l_len = len;
    return fcntl(fd, F_SETLKW, &fl);
}

int table_lock(const Table *t, off_t offset, short type)
{
    return lock_region(t->fd, type, offset, (off_t)t->rec_size);
}

int table_unlock(const Table *t, off_t offset)
{
    return lock_region(t->fd, F_UNLCK, offset, (off_t)t->rec_size);
}

int table_lock_file(const Table *t, short type)
{
    return lock_region(t->fd, type, 0, 0);
}

int table_unlock_file(const Table *t)
{
    return lock_region(t->fd, F_UNLCK, 0, 0);
}

int table_read(const Table *t, off_t offset, void *out)
{
    ssize_t n = pread(t->fd, out, t->rec_size, offset);
    if (n < 0 || (size_t)n != t->rec_size)
        return -1;
    return 0;
}

int table_write(const Table *t, off_t offset, const void *rec)
{
    ssize_t n = pwrite(t->fd, rec, t->rec_size, offset);
    if (n < 0 || (size_t)n != t->rec_size)
        return -1;
    if (fsync(t->fd) < 0)
        return -1;
    return 0;
}

int table_scan(const Table *t, off_t *cursor, void *out)
{
    ssize_t n = pread(t->fd, out, t->rec_size, *cursor);
    if (n < 0)
        return -1;
    if (n == 0)
        return 0;
    if ((size_t)n != t->rec_size)
        return 0; /* a record that another process is still appending (the
                   * write isn't atomic: its tail can be visible before its
                   * end). Treat it as not there yet; an unlocked reader must
                   * not mistake it for corruption. Code that changes the
                   * file holds the whole-file lock, where no such record
                   * exists, and checks the file size is a whole number of
                   * records (aligned() below). */
    *cursor += (off_t)n;
    return 1;
}

/* Under the whole-file lock: is the file a whole number of records? If
 * not it is genuinely damaged, and appending or removing would misalign
 * every record after it, so those operations refuse. */
static int aligned(const Table *t, off_t end)
{
    return end >= 0 && end % (off_t)t->rec_size == 0;
}

static int rec_id(const Table *t, const void *rec)
{
    int id;
    memcpy(&id, (const char *)rec + t->id_offset, sizeof(id));
    return id;
}

int table_find(const Table *t, int id, void *out, off_t *offset)
{
    if (id <= 0)
        return -1;

    /* Fast path: ids start at 1 and are appended in order, so in a
     * table nothing has been removed from, record `id` sits at slot
     * id-1. The id check makes a wrong guess harmless. */
    off_t guess = (off_t)(id - 1) * (off_t)t->rec_size;
    if (table_read(t, guess, out) == 0 && rec_id(t, out) == id) {
        if (offset)
            *offset = guess;
        return 0;
    }

    off_t cursor = 0;
    for (;;) {
        int rc = table_scan(t, &cursor, out);
        if (rc < 0)
            return -3;
        if (rc == 0)
            return -1;
        if (rec_id(t, out) == id) {
            if (offset)
                *offset = cursor - (off_t)t->rec_size;
            return 0;
        }
    }
}

int table_update(Table *t, int id, table_mutate_fn fn, void *ctx)
{
    char rec[t->rec_size];
    off_t offset;
    int rc = table_find(t, id, rec, &offset);
    if (rc != 0)
        return rc;

    if (table_lock(t, offset, F_WRLCK) < 0)
        return -3;
    if (table_read(t, offset, rec) < 0) {
        rc = -3;
    } else if (rec_id(t, rec) != id) {
        rc = -1; /* moved by a concurrent table_remove() */
    } else {
        rc = fn(rec, ctx);
        if (rc == 0 && table_write(t, offset, rec) < 0)
            rc = -3;
    }
    table_unlock(t, offset);
    return rc;
}

/* Highest id ever issued: max(.seq value, largest id in the file).
 * Taking the max with a real scan means a missing or stale .seq (e.g.
 * from a data file created by an older build) can only make ids larger,
 * never reuse one. Caller holds the whole-file write lock. */
static int table_high_water(const Table *t)
{
    int seq = 0;
    if (pread(t->seq_fd, &seq, sizeof(seq), 0) != (ssize_t)sizeof(seq))
        seq = 0;

    int max_id = seq;
    off_t cursor = 0;
    char buf[t->rec_size];
    for (;;) {
        int rc = table_scan(t, &cursor, buf);
        if (rc < 0)
            return -1;
        if (rc == 0)
            break;
        int id = rec_id(t, buf);
        if (id > max_id)
            max_id = id;
    }
    return max_id;
}

int table_append(Table *t, void *rec)
{
    if (table_lock_file(t, F_WRLCK) < 0)
        return -1;

    int id = -1;
    int high = table_high_water(t);
    off_t end = lseek(t->fd, 0, SEEK_END);
    if (high >= 0 && aligned(t, end)) {
        int next = high + 1;
        memcpy((char *)rec + t->id_offset, &next, sizeof(next));
        if (table_write(t, end, rec) == 0) {
            /* Record first, then the high-water mark: if we crash in
             * between, table_high_water()'s scan still sees this id. */
            if (pwrite(t->seq_fd, &next, sizeof(next), 0) == (ssize_t)sizeof(next))
                fsync(t->seq_fd);
            id = next;
        }
    }

    table_unlock_file(t);
    return id;
}

/* Caller holds the whole-file write lock. */
static int remove_locked(Table *t, off_t offset)
{
    int rc = -1;
    off_t end = lseek(t->fd, 0, SEEK_END);
    off_t last_offset = end - (off_t)t->rec_size;

    if (aligned(t, end) && last_offset >= 0 && offset <= last_offset) {
        /* Make sure the high-water mark already covers every id in the
         * file before any of them disappears from it. */
        int high = table_high_water(t);
        if (high >= 0 &&
            pwrite(t->seq_fd, &high, sizeof(high), 0) == (ssize_t)sizeof(high) &&
            fsync(t->seq_fd) == 0) {
            char buf[t->rec_size];
            if (offset == last_offset ||
                (table_read(t, last_offset, buf) == 0 && table_write(t, offset, buf) == 0)) {
                if (ftruncate(t->fd, last_offset) == 0 && fsync(t->fd) == 0)
                    rc = 0;
            }
        }
    }
    return rc;
}

int table_remove(Table *t, off_t offset)
{
    if (table_lock_file(t, F_WRLCK) < 0)
        return -1;
    int rc = remove_locked(t, offset);
    table_unlock_file(t);
    return rc;
}

int table_remove_id_locked(Table *t, int id, void *out)
{
    off_t offset;
    int rc = table_find(t, id, out, &offset);
    if (rc == 0)
        rc = remove_locked(t, offset) == 0 ? 0 : -3;
    return rc;
}

int table_remove_id(Table *t, int id, void *out)
{
    /* Find and remove under one whole-file lock, so the record can't be
     * moved by another remover between locating it and deleting it. */
    if (table_lock_file(t, F_WRLCK) < 0)
        return -3;
    int rc = table_remove_id_locked(t, id, out);
    table_unlock_file(t);
    return rc;
}

/* ------------------------------------------------------------------ */
/* write-ahead log building blocks                                     */
/* ------------------------------------------------------------------ */

static int write_seq(Table *t, int value)
{
    if (pwrite(t->seq_fd, &value, sizeof(value), 0) != (ssize_t)sizeof(value))
        return -1;
    return fsync(t->seq_fd);
}

int table_reserve_id_locked(Table *t)
{
    int high = table_high_water(t);
    return (high >= 0 && write_seq(t, high + 1) == 0) ? high + 1 : -1;
}

int table_reserve_id(Table *t)
{
    if (table_lock_file(t, F_WRLCK) < 0)
        return -1;
    int id = table_reserve_id_locked(t);
    table_unlock_file(t);
    return id;
}

/* Append rec (keeping its id) at the end; caller holds the file lock. */
static int append_locked(Table *t, const void *rec)
{
    off_t end = lseek(t->fd, 0, SEEK_END);
    if (!aligned(t, end) || table_write(t, end, rec) < 0)
        return -3;
    int seq = 0;
    if (pread(t->seq_fd, &seq, sizeof(seq), 0) != (ssize_t)sizeof(seq))
        seq = 0;
    int id = rec_id(t, rec);
    if (id > seq)
        write_seq(t, id);
    return 0;
}

int table_put_locked(Table *t, const void *rec)
{
    char cur[t->rec_size];
    off_t offset;
    int rc = table_find(t, rec_id(t, rec), cur, &offset);
    if (rc == 0)
        return table_write(t, offset, rec) == 0 ? 0 : -3;
    if (rc == -1)
        return append_locked(t, rec);
    return -3;
}

int table_put(Table *t, const void *rec)
{
    char cur[t->rec_size];
    off_t offset;
    int rc = table_find(t, rec_id(t, rec), cur, &offset);
    if (rc == 0)
        return table_write(t, offset, rec) == 0 ? 0 : -3;
    if (rc != -1)
        return -3;

    if (table_lock_file(t, F_WRLCK) < 0)
        return -3;
    /* Re-check under the lock: never append a second copy of an id. */
    rc = table_find(t, rec_id(t, rec), cur, &offset);
    if (rc == 0)
        rc = table_write(t, offset, rec) == 0 ? 0 : -3;
    else if (rc == -1)
        rc = append_locked(t, rec);
    table_unlock_file(t);
    return rc;
}

int table_put_if(Table *t, const void *rec, const void *expected, int *result)
{
    if (table_lock_file(t, F_WRLCK) < 0)
        return -3;
    char cur[t->rec_size];
    off_t offset;
    int rc = table_find(t, rec_id(t, rec), cur, &offset);
    if (rc == -3) {
        table_unlock_file(t);
        return -3;
    }
    int found = rc == 0;
    rc = 0;
    if (found && memcmp(cur, rec, t->rec_size) == 0)
        *result = 0;                                   /* already done */
    else if (found && expected && memcmp(cur, expected, t->rec_size) == 0)
        *result = table_write(t, offset, rec) == 0 ? 1 : (rc = -3, 0);
    else if (!found && !expected)
        *result = append_locked(t, rec) == 0 ? 1 : (rc = -3, 0);
    else
        *result = -1;                                  /* changed by someone else */
    table_unlock_file(t);
    return rc;
}

int table_remove_if(Table *t, int id, const void *expected, int *result)
{
    if (table_lock_file(t, F_WRLCK) < 0)
        return -3;
    char cur[t->rec_size];
    off_t offset;
    int rc = table_find(t, id, cur, &offset);
    if (rc == -1) {
        *result = 0;                                   /* already removed */
        rc = 0;
    } else if (rc == 0 && memcmp(cur, expected, t->rec_size) == 0) {
        rc = remove_locked(t, offset) == 0 ? 0 : -3;
        *result = rc == 0 ? 1 : 0;
    } else if (rc == 0) {
        *result = -1;
    }
    table_unlock_file(t);
    return rc;
}
