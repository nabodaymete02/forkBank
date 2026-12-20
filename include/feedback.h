/*
 * feedback.h — data access for data/feedback.dat.
 * Return convention: 0 = success, -1 = not found, -2 = invalid state,
 * -3 = I/O error.
 */
#ifndef FEEDBACK_H
#define FEEDBACK_H

#include "common.h"
#include "store.h"

int feedback_submit(Table *t, int customer_id, const char *message, Feedback *out);
int feedback_find(const Table *t, int feedback_id, Feedback *out, off_t *offset);

/* Fills up to `max` matches; *total (if non-NULL) gets the full count. */
int feedback_list_by_status(const Table *t, const char *status, Feedback *out_arr, int max,
                            int *count, int *total);

/* Manager action: pending -> reviewed. -2 if already reviewed. */
int feedback_mark_reviewed(Table *t, int feedback_id);

#endif /* FEEDBACK_H */
