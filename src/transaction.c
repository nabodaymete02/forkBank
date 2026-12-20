#include "transaction.h"

#include <string.h>
#include <time.h>

int transaction_new(Table *t, Transaction *out, int customer_id, const char *type,
                    money_t amount, money_t balance_after, int ref_id)
{
    memset(out, 0, sizeof(*out));
    int id = table_reserve_id(t);
    if (id < 0)
        return -3;
    out->transaction_id = id;
    out->customer_id = customer_id;
    strncpy(out->type, type, TYPE_LEN - 1);
    out->amount = amount;
    out->balance_after = balance_after;
    out->ref_id = ref_id;

    time_t now = time(NULL);
    struct tm tm_buf;
    localtime_r(&now, &tm_buf);
    strftime(out->timestamp, TS_LEN, "%Y-%m-%d %H:%M:%S", &tm_buf);
    return 0;
}

int transaction_list_by_customer(const Table *t, int customer_id,
                                 const char *from, const char *to,
                                 Transaction *out_arr, int max, int *count, int *total)
{
    off_t cursor = 0;
    Transaction rec;
    int matched = 0;

    /* out_arr is used as a ring buffer so only the newest `max`
     * matches are kept, without knowing the total up front. */
    for (;;) {
        int rc = table_scan(t, &cursor, &rec);
        if (rc < 0)
            return -3;
        if (rc == 0)
            break;
        if (rec.customer_id != customer_id)
            continue;
        /* Timestamps start "YYYY-MM-DD", so comparing the first 10
         * characters compares dates. */
        if (from[0] && strncmp(rec.timestamp, from, 10) < 0)
            continue;
        if (to[0] && strncmp(rec.timestamp, to, 10) > 0)
            continue;
        if (max > 0)
            out_arr[matched % max] = rec;
        matched++;
    }

    int n = matched < max ? matched : max;
    if (matched > max && max > 0) {
        /* Rotate the ring so the oldest kept entry comes first. */
        Transaction tmp[max];
        int start = matched % max;
        for (int i = 0; i < max; i++)
            tmp[i] = out_arr[(start + i) % max];
        memcpy(out_arr, tmp, sizeof(Transaction) * (size_t)max);
    }
    *count = n;
    *total = matched;
    return 0;
}
