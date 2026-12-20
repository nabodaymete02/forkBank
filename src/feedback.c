#include "feedback.h"

#include <string.h>

int feedback_submit(Table *t, int customer_id, const char *message, Feedback *out)
{
    Feedback rec;
    memset(&rec, 0, sizeof(rec));
    rec.customer_id = customer_id;
    strncpy(rec.message, message, MSG_LEN - 1);
    strncpy(rec.status, FEEDBACK_PENDING, STATUS_LEN - 1);

    if (table_append(t, &rec) < 0)
        return -3;
    if (out)
        *out = rec;
    return 0;
}

int feedback_find(const Table *t, int feedback_id, Feedback *out, off_t *offset)
{
    return table_find(t, feedback_id, out, offset);
}

int feedback_list_by_status(const Table *t, const char *status, Feedback *out_arr, int max,
                            int *count, int *total)
{
    off_t cursor = 0;
    Feedback rec;
    int n = 0, matched = 0;
    for (;;) {
        int rc = table_scan(t, &cursor, &rec);
        if (rc < 0)
            return -3;
        if (rc == 0)
            break;
        if (strcmp(rec.status, status) != 0)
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

static int mutate_reviewed(void *vrec, void *vctx)
{
    (void)vctx;
    Feedback *rec = vrec;
    if (strcmp(rec->status, FEEDBACK_REVIEWED) == 0)
        return -2;
    memset(rec->status, 0, STATUS_LEN);
    strncpy(rec->status, FEEDBACK_REVIEWED, STATUS_LEN - 1);
    return 0;
}

int feedback_mark_reviewed(Table *t, int feedback_id)
{
    return table_update(t, feedback_id, mutate_reviewed, NULL);
}
