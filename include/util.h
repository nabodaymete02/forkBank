/*
 * util.h — strict input parsing, money formatting and password hashing.
 *
 * Everything a client types arrives as text; this module is the one
 * place that turns it into numbers or validated strings, so no menu can
 * accidentally accept "nan", "1e999", "12abc" or a 300-character name.
 */
#ifndef UTIL_H
#define UTIL_H

#include "common.h"

#include <stddef.h>

/* Parse a positive amount like "250", "250.5" or "250.75" into cents.
 * Rejects signs, exponents, "nan"/"inf", more than two decimals,
 * anything after the number, zero, and values above MONEY_MAX_TXN.
 * Returns 0 on success, -1 if invalid. */
int parse_money(const char *s, money_t *out);

/* Same as parse_money() but also accepts zero (opening balances). */
int parse_money_allow_zero(const char *s, money_t *out);

/* Format cents as "1234.50" (with a leading '-' if negative).
 * `buf` should be at least 32 bytes. Returns buf. */
char *fmt_money(char *buf, size_t bufsize, money_t cents);

/* Parse a strictly positive decimal int with nothing else on the line
 * (surrounding spaces allowed). Returns 0 on success, -1 if invalid. */
int parse_id(const char *s, int *out);

/* Parse an int in [lo, hi]. Returns 0 on success, -1 if invalid. */
int parse_int_range(const char *s, int lo, int hi, int *out);

/* Trim leading/trailing whitespace in place. Returns s. */
char *trim(char *s);

/* 1..maxlen printable characters (after trimming). Returns 0 if OK. */
int valid_text(const char *s, size_t maxlen);

/* PASS_MIN..PASS_MAX printable, non-space characters. Returns 0 if OK. */
int valid_password(const char *s);

/* "YYYY-MM-DD" with plausible month/day, or the empty string. */
int valid_date_or_empty(const char *s);

/* Hash `plain` with a fresh random salt (SHA-512 crypt, "$6$...") into
 * out[HASH_LEN]. Returns 0 on success, -1 on error. */
int password_hash(const char *plain, char out[HASH_LEN]);

/* Constant-time check of `plain` against a stored hash. Returns 1 if it
 * matches, 0 otherwise (including a malformed/empty stored hash). */
int password_verify(const char *plain, const char *stored_hash);

/* Burns the same CPU time as a real verify, used when the account
 * doesn't exist so response timing doesn't reveal which IDs are valid. */
void password_dummy_verify(const char *plain);

/* Single-instance lock on the data directory: an exclusive flock() on
 * LOCK_FILE, held for as long as the returned descriptor stays open in
 * ANY process. flock() locks belong to the open file, which fork()
 * shares — so the server's children keep it locked even if the parent
 * dies, and a new server (or init_data --force) can't start on the same
 * data until every one of them is gone.
 * Returns the fd (keep it open; never close it in children), -1 if
 * another process holds the lock, or -2 if the lock couldn't be taken
 * for another reason (errno set). */
int instance_lock(const char *path);

#endif /* UTIL_H */
