#include "util.h"

#include <crypt.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* text                                                                */
/* ------------------------------------------------------------------ */

char *trim(char *s)
{
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1]))
        s[--len] = '\0';
    size_t start = 0;
    while (s[start] && isspace((unsigned char)s[start]))
        start++;
    if (start > 0)
        memmove(s, s + start, len - start + 1);
    return s;
}

int valid_text(const char *s, size_t maxlen)
{
    size_t len = strlen(s);
    if (len == 0 || len > maxlen)
        return -1;
    for (size_t i = 0; i < len; i++)
        if (!isprint((unsigned char)s[i]))
            return -1;
    return 0;
}

int valid_password(const char *s)
{
    size_t len = strlen(s);
    if (len < PASS_MIN || len > PASS_MAX)
        return -1;
    for (size_t i = 0; i < len; i++)
        if (!isgraph((unsigned char)s[i]))
            return -1;
    return 0;
}

int valid_date_or_empty(const char *s)
{
    if (s[0] == '\0')
        return 0;
    if (strlen(s) != 10 || s[4] != '-' || s[7] != '-')
        return -1;
    for (int i = 0; i < 10; i++)
        if (i != 4 && i != 7 && !isdigit((unsigned char)s[i]))
            return -1;
    int month = (s[5] - '0') * 10 + (s[6] - '0');
    int day = (s[8] - '0') * 10 + (s[9] - '0');
    return (month >= 1 && month <= 12 && day >= 1 && day <= 31) ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* numbers                                                             */
/* ------------------------------------------------------------------ */

int parse_int_range(const char *s, int lo, int hi, int *out)
{
    while (isspace((unsigned char)*s))
        s++;
    if (!isdigit((unsigned char)*s) && *s != '-')
        return -1;
    errno = 0;
    char *end;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s)
        return -1;
    while (isspace((unsigned char)*end))
        end++;
    if (*end != '\0' || v < lo || v > hi)
        return -1;
    *out = (int)v;
    return 0;
}

int parse_id(const char *s, int *out)
{
    return parse_int_range(s, 1, INT_MAX, out);
}

static int parse_money_impl(const char *s, money_t *out, int allow_zero)
{
    while (isspace((unsigned char)*s))
        s++;

    money_t whole = 0;
    int digits = 0;
    while (isdigit((unsigned char)*s)) {
        whole = whole * 10 + (*s - '0');
        if (whole > MONEY_MAX_TXN / 100)
            return -1; /* stop before it could overflow */
        s++;
        digits++;
    }

    money_t frac = 0;
    int frac_digits = 0;
    if (*s == '.') {
        s++;
        while (isdigit((unsigned char)*s)) {
            if (++frac_digits > 2)
                return -1; /* no fractions of a paisa/cent */
            frac = frac * 10 + (*s - '0');
            s++;
        }
        if (frac_digits == 1)
            frac *= 10;
    }
    if (digits == 0 && frac_digits == 0)
        return -1;

    while (isspace((unsigned char)*s))
        s++;
    if (*s != '\0')
        return -1; /* trailing junk: "12abc", "1e5", "nan", ... */

    money_t cents = whole * 100 + frac;
    if (cents > MONEY_MAX_TXN || (cents == 0 && !allow_zero))
        return -1;
    *out = cents;
    return 0;
}

int parse_money(const char *s, money_t *out)
{
    return parse_money_impl(s, out, 0);
}

int parse_money_allow_zero(const char *s, money_t *out)
{
    return parse_money_impl(s, out, 1);
}

char *fmt_money(char *buf, size_t bufsize, money_t cents)
{
    const char *sign = cents < 0 ? "-" : "";
    /* Negate as unsigned so INT64_MIN can't overflow. */
    uint64_t abs = cents < 0 ? (uint64_t)0 - (uint64_t)cents : (uint64_t)cents;
    snprintf(buf, bufsize, "%s%llu.%02llu", sign,
             (unsigned long long)(abs / 100), (unsigned long long)(abs % 100));
    return buf;
}

/* ------------------------------------------------------------------ */
/* passwords                                                           */
/* ------------------------------------------------------------------ */

static const char SALT_CHARS[] =
    "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";

int password_hash(const char *plain, char out[HASH_LEN])
{
    unsigned char rnd[16];
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0)
        return -1;
    ssize_t n = read(fd, rnd, sizeof(rnd));
    close(fd);
    if (n != (ssize_t)sizeof(rnd))
        return -1;

    char setting[3 + sizeof(rnd) + 2] = "$6$";
    for (size_t i = 0; i < sizeof(rnd); i++)
        setting[3 + i] = SALT_CHARS[rnd[i] % 64];
    setting[3 + sizeof(rnd)] = '$';
    setting[4 + sizeof(rnd)] = '\0';

    const char *h = crypt(plain, setting);
    if (!h || h[0] == '*' || strlen(h) >= HASH_LEN)
        return -1;
    strcpy(out, h);
    return 0;
}

int password_verify(const char *plain, const char *stored_hash)
{
    if (strncmp(stored_hash, "$6$", 3) != 0)
        return 0;
    const char *h = crypt(plain, stored_hash);
    if (!h || h[0] == '*')
        return 0;

    size_t hl = strlen(h), sl = strlen(stored_hash);
    if (hl != sl)
        return 0;
    /* Compare every byte regardless of where the first mismatch is, so
     * timing doesn't leak how much of the hash matched. */
    unsigned char diff = 0;
    for (size_t i = 0; i < hl; i++)
        diff |= (unsigned char)(h[i] ^ stored_hash[i]);
    return diff == 0;
}

void password_dummy_verify(const char *plain)
{
    static const char dummy[] =
        "$6$saltsaltsaltsalt$"
        "fZ0lXhcQZ3WqfNw4Zc7Zr3fJYzL0Jq0rXzqCq9cQ1u7dF5a0zKzq3xq8y0hC2l3oZ1o2m3n4p5q6r7s8t9u0v1";
    (void)password_verify(plain, dummy);
}

int instance_lock(const char *path)
{
    int fd = open(path, O_RDWR | O_CREAT, 0644);
    if (fd < 0)
        return -2;
    if (flock(fd, LOCK_EX | LOCK_NB) < 0) {
        int err = errno;
        close(fd);
        errno = err;
        return err == EWOULDBLOCK ? -1 : -2;
    }
    /* For humans: who holds it. */
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "%ld\n", (long)getpid());
    if (ftruncate(fd, 0) == 0 && pwrite(fd, buf, (size_t)n, 0) != n) {
        /* informational only */
    }
    return fd;
}
