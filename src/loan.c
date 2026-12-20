#include "loan.h"

#include <string.h>

int loan_apply(Table *t, int user_id, money_t amount, Loan *out)
{
    if (amount <= 0 || amount > MONEY_MAX_TXN)
        return -2;

    Loan rec;
    memset(&rec, 0, sizeof(rec));
    rec.user_id = user_id;
    rec.amount = amount;
    strncpy(rec.status, LOAN_PENDING, STATUS_LEN - 1);
    rec.assigned_employee_id = 0;

    if (table_append(t, &rec) < 0)
        return -3;
    if (out)
        *out = rec;
    return 0;
}

int loan_find(const Table *t, int loan_id, Loan *out, off_t *offset)
{
    return table_find(t, loan_id, out, offset);
}

/* ------------------------------------------------------------------ */
/* listing                                                             */
/* ------------------------------------------------------------------ */

typedef int (*loan_pred)(const Loan *rec, const void *arg);

static int list_where(const Table *t, loan_pred pred, const void *arg,
                      Loan *out_arr, int max, int *count, int *total)
{
    off_t cursor = 0;
    Loan rec;
    int n = 0, matched = 0;
    for (;;) {
        int rc = table_scan(t, &cursor, &rec);
        if (rc < 0)
            return -3;
        if (rc == 0)
            break;
        if (!pred(&rec, arg))
            continue;
        if (n < max)
            out_arr[n++] = rec;
        matched++;
    }
    *count = n;
    if (total)
        *total = matched;
    return 0;
}

static int by_user(const Loan *r, const void *a) { return r->user_id == *(const int *)a; }
static int by_status(const Loan *r, const void *a) { return strcmp(r->status, (const char *)a) == 0; }
static int by_employee(const Loan *r, const void *a) { return r->assigned_employee_id == *(const int *)a; }

int loan_list_by_user(const Table *t, int user_id, Loan *out_arr, int max, int *count, int *total)
{
    return list_where(t, by_user, &user_id, out_arr, max, count, total);
}

int loan_list_by_status(const Table *t, const char *status, Loan *out_arr, int max, int *count, int *total)
{
    return list_where(t, by_status, status, out_arr, max, count, total);
}

int loan_list_by_employee(const Table *t, int employee_id, Loan *out_arr, int max, int *count, int *total)
{
    return list_where(t, by_employee, &employee_id, out_arr, max, count, total);
}

/* ------------------------------------------------------------------ */
/* state transitions                                                   */
/* ------------------------------------------------------------------ */

static void set_status(Loan *rec, const char *status)
{
    memset(rec->status, 0, STATUS_LEN);
    strncpy(rec->status, status, STATUS_LEN - 1);
}

static int mutate_assign(void *vrec, void *vctx)
{
    Loan *rec = vrec;
    if (strcmp(rec->status, LOAN_PENDING) != 0)
        return -2;
    rec->assigned_employee_id = *(int *)vctx;
    set_status(rec, LOAN_ASSIGNED);
    return 0;
}

int loan_assign(Table *t, int loan_id, int employee_id)
{
    return table_update(t, loan_id, mutate_assign, &employee_id);
}

static int mutate_unassign(void *vrec, void *vctx)
{
    Loan *rec = vrec;
    if (strcmp(rec->status, LOAN_ASSIGNED) != 0 || rec->assigned_employee_id != *(int *)vctx)
        return -2;
    rec->assigned_employee_id = 0;
    set_status(rec, LOAN_PENDING);
    return 0;
}

int loan_unassign(Table *t, int loan_id, int employee_id)
{
    return table_update(t, loan_id, mutate_unassign, &employee_id);
}

int loan_unassign_all(Table *t, int employee_id, int *moved)
{
    off_t cursor = 0;
    Loan rec;
    int n = 0;
    for (;;) {
        int rc = table_scan(t, &cursor, &rec);
        if (rc < 0)
            return -3;
        if (rc == 0)
            break;
        if (rec.assigned_employee_id == employee_id && strcmp(rec.status, LOAN_ASSIGNED) == 0 &&
            loan_unassign(t, rec.loan_id, employee_id) == 0)
            n++;
    }
    if (moved)
        *moved = n;
    return 0;
}
