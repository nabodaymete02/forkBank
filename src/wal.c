#include "wal.h"

#include "common.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define WAL_MAGIC 0x4C415742u /* "BWAL" */

typedef struct {
    uint32_t magic;
    uint32_t nops;
    uint64_t body_len;
    uint64_t checksum;  /* FNV-1a over the body: detects a torn write */
} WalHeader;

typedef struct {
    int32_t  is_delete;
    int32_t  has_before;
    char     table[TABLE_NAME_LEN];
    int32_t  id;
    uint32_t rec_size;
    /* followed by: before[rec_size] if has_before, after[rec_size] if !is_delete */
} WalOpHeader;

#define WAL_BUF_MAX (sizeof(WalHeader) + WAL_MAX_OPS * (sizeof(WalOpHeader) + 2 * WAL_MAX_REC))

/* This process's journal. Re-opened after fork(): a child must never
 * share its parent's journal file. */
static int   g_fd = -1;
static pid_t g_owner = 0;
static int   g_poisoned = 0;
static char  g_path[128];

static uint64_t fnv1a(const unsigned char *p, size_t n)
{
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static int fsync_dir(const char *dir)
{
    int fd = open(dir, O_RDONLY);
    if (fd < 0)
        return -1;
    int rc = fsync(fd);
    close(fd);
    return rc;
}

/* Delete a journal and make the deletion durable: if the directory
 * entry could come back after a power cut, a committed journal would be
 * replayed over newer data at the next start. */
static void remove_journal(const char *path)
{
    unlink(path);
    fsync_dir(WAL_DIR);
}

static int journal_fd(void)
{
    pid_t me = getpid();
    if (g_fd >= 0 && g_owner == me)
        return g_fd;
    if (g_fd >= 0)
        close(g_fd); /* inherited from the parent: not ours */
    g_fd = -1;
    g_poisoned = 0;

    mkdir(DATA_DIR, 0755);
    mkdir(WAL_DIR, 0755);
    snprintf(g_path, sizeof(g_path), "%s/%d.wal", WAL_DIR, (int)me);

    /* A leftover non-empty journal with our pid belongs to an earlier
     * process that died before it was recovered: keep it for recovery
     * under another name rather than overwrite it. */
    struct stat st;
    if (stat(g_path, &st) == 0 && st.st_size > 0) {
        char keep[160];
        snprintf(keep, sizeof(keep), "%s/%d-%ld.wal", WAL_DIR, (int)me, (long)time(NULL));
        rename(g_path, keep);
    }

    g_fd = open(g_path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (g_fd < 0)
        return -1;
    fsync_dir(WAL_DIR); /* make sure the file itself survives a crash */
    g_owner = me;
    return g_fd;
}

void wal_close(void)
{
    if (g_fd >= 0 && g_owner == getpid()) {
        close(g_fd);
        struct stat st;
        if (!g_poisoned && stat(g_path, &st) == 0 && st.st_size == 0)
            unlink(g_path);
    }
    g_fd = -1;
}

/* ------------------------------------------------------------------ */
/* building a transaction                                              */
/* ------------------------------------------------------------------ */

void wal_begin(WalTxn *w)
{
    w->n = 0;
    w->nheld = 0;
}

void wal_hold_file(WalTxn *w, Table *t)
{
    if (w->nheld < WAL_MAX_HELD)
        w->held[w->nheld++] = t;
}

static int is_held(const WalTxn *w, const Table *t)
{
    for (int i = 0; i < w->nheld; i++)
        if (w->held[i] == t)
            return 1;
    return 0;
}

static int rec_id_of(const Table *t, const void *rec)
{
    int id;
    memcpy(&id, (const char *)rec + t->id_offset, sizeof(id));
    return id;
}

int wal_put(WalTxn *w, Table *t, const void *before, const void *after)
{
    if (w->n >= WAL_MAX_OPS || t->rec_size > WAL_MAX_REC)
        return -1;
    WalOp *op = &w->ops[w->n++];
    op->is_delete = 0;
    op->has_before = before != NULL;
    op->table = t;
    op->id = rec_id_of(t, after);
    if (before)
        memcpy(op->before, before, t->rec_size);
    memcpy(op->after, after, t->rec_size);
    return 0;
}

int wal_delete(WalTxn *w, Table *t, const void *before)
{
    if (w->n >= WAL_MAX_OPS || t->rec_size > WAL_MAX_REC)
        return -1;
    WalOp *op = &w->ops[w->n++];
    op->is_delete = 1;
    op->has_before = 1;
    op->table = t;
    op->id = rec_id_of(t, before);
    memcpy(op->before, before, t->rec_size);
    return 0;
}

/* ------------------------------------------------------------------ */
/* commit                                                              */
/* ------------------------------------------------------------------ */

static size_t serialize(const WalTxn *w, unsigned char *buf)
{
    size_t off = sizeof(WalHeader);
    for (int i = 0; i < w->n; i++) {
        const WalOp *op = &w->ops[i];
        WalOpHeader oh;
        memset(&oh, 0, sizeof(oh));
        oh.is_delete = op->is_delete;
        oh.has_before = op->has_before;
        snprintf(oh.table, sizeof(oh.table), "%s", op->table->name);
        oh.id = op->id;
        oh.rec_size = (uint32_t)op->table->rec_size;
        memcpy(buf + off, &oh, sizeof(oh));
        off += sizeof(oh);
        if (op->has_before) {
            memcpy(buf + off, op->before, oh.rec_size);
            off += oh.rec_size;
        }
        if (!op->is_delete) {
            memcpy(buf + off, op->after, oh.rec_size);
            off += oh.rec_size;
        }
    }
    WalHeader h = { WAL_MAGIC, (uint32_t)w->n, off - sizeof(WalHeader), 0 };
    h.checksum = fnv1a(buf + sizeof(WalHeader), h.body_len);
    memcpy(buf, &h, sizeof(h));
    return off;
}

int wal_commit(WalTxn *w)
{
    if (w->n == 0)
        return 0;
    if (g_poisoned && g_owner == getpid())
        return -3;
    int fd = journal_fd();
    if (fd < 0)
        return -3;

    static unsigned char buf[WAL_BUF_MAX];
    size_t len = serialize(w, buf);

    /* 1. The commit point: the whole intent is on disk. */
    if (pwrite(fd, buf, len, 0) != (ssize_t)len || ftruncate(fd, (off_t)len) < 0 || fsync(fd) < 0) {
        if (ftruncate(fd, 0) == 0)
            fsync(fd);
        return -3; /* nothing was applied */
    }

    /* 2. Apply. The caller holds the locks on every existing record, so
     *    nobody else can see a half-applied state. */
    for (int i = 0; i < w->n; i++) {
        WalOp *op = &w->ops[i];
        int held = is_held(w, op->table);
        int rc;
        if (op->is_delete) {
            unsigned char tmp[WAL_MAX_REC];
            rc = held ? table_remove_id_locked(op->table, op->id, tmp)
                      : table_remove_id(op->table, op->id, tmp);
            if (rc == -1)
                rc = 0; /* already gone */
        } else {
            rc = held ? table_put_locked(op->table, op->after) : table_put(op->table, op->after);
        }
        if (rc != 0) {
            /* Keep the journal so recovery can finish the job, and
             * refuse further journaled work in this process so it is
             * never overwritten. */
            g_poisoned = 1;
            fprintf(stderr, "wal: applying change %d of %d failed (%s #%d); "
                            "left for recovery in %s\n", i + 1, w->n, op->table->name, op->id, g_path);
            return ERR_UNFINISHED;
        }
    }

    /* 3. Done: an empty journal means "nothing pending". */
    if (ftruncate(fd, 0) < 0 || fsync(fd) < 0) {
        g_poisoned = 1;
        return ERR_UNFINISHED; /* applied, but the journal could not be cleared */
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* recovery                                                            */
/* ------------------------------------------------------------------ */

static Table *find_table(Table **tables, int n, const char *name)
{
    for (int i = 0; i < n; i++)
        if (strncmp(tables[i]->name, name, TABLE_NAME_LEN) == 0)
            return tables[i];
    return NULL;
}

int wal_recover_file(const char *path, Table **tables, int ntables, int strict,
                     wal_report_fn report, void *arg)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    static unsigned char buf[WAL_BUF_MAX];
    ssize_t len = read(fd, buf, sizeof(buf));
    close(fd);
    if (len < 0)
        return -1;

    WalHeader h;
    if ((size_t)len < sizeof(h)) {
        remove_journal(path); /* empty or torn header: nothing was committed */
        return 0;
    }
    memcpy(&h, buf, sizeof(h));
    if (h.magic != WAL_MAGIC || h.body_len != (uint64_t)len - sizeof(h) ||
        h.checksum != fnv1a(buf + sizeof(h), h.body_len) || h.nops > WAL_MAX_OPS) {
        remove_journal(path); /* torn: the crash came before the commit point */
        return 0;
    }

    int applied = 0;
    size_t off = sizeof(h);
    for (uint32_t i = 0; i < h.nops; i++) {
        WalOpHeader oh;
        memcpy(&oh, buf + off, sizeof(oh));
        off += sizeof(oh);
        const unsigned char *before = oh.has_before ? buf + off : NULL;
        off += oh.has_before ? oh.rec_size : 0;
        const unsigned char *after = oh.is_delete ? NULL : buf + off;
        off += oh.is_delete ? 0 : oh.rec_size;

        oh.table[TABLE_NAME_LEN - 1] = '\0';
        Table *t = find_table(tables, ntables, oh.table);
        if (!t || t->rec_size != oh.rec_size) {
            if (report)
                report(oh.table, oh.id, arg);
            continue;
        }

        int result = 0, rc;
        if (strict) {
            rc = oh.is_delete ? table_remove_if(t, oh.id, before, &result)
                              : table_put_if(t, after, before, &result);
        } else {
            unsigned char tmp[WAL_MAX_REC];
            rc = oh.is_delete ? table_remove_id(t, oh.id, tmp) : table_put(t, after);
            if (rc == -1)
                rc = 0;
            result = 1;
        }
        if (rc != 0)
            return -1; /* I/O error: keep the journal for next time */
        if (result == 1)
            applied++;
        else if (result == -1 && report)
            report(oh.table, oh.id, arg);
    }
    remove_journal(path);
    return applied;
}

int wal_recover_all(Table **tables, int ntables, wal_report_fn report, void *arg)
{
    DIR *d = opendir(WAL_DIR);
    if (!d)
        return 0;
    int journals = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        size_t n = strlen(e->d_name);
        if (n < 5 || strcmp(e->d_name + n - 4, ".wal") != 0)
            continue;
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", WAL_DIR, e->d_name);
        if (wal_recover_file(path, tables, ntables, 0, report, arg) > 0)
            journals++;
    }
    closedir(d);
    return journals;
}
