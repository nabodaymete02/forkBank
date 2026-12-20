/*
 * init_data.c — one-shot setup utility. Creates every data file
 * and seeds them with one administrator, one manager, one employee and
 * two customers, so the server has something to log in to right away.
 *
 * Run with no arguments to create files only if they don't already
 * exist (safe to run more than once). Pass --force to wipe and
 * recreate everything from scratch — required after upgrading from a
 * build with a different record layout.
 *
 * Uses the same store.c / entity modules as the server, so ids are
 * assigned and passwords hashed exactly the way the server would.
 */
#include "admin.h"
#include "common.h"
#include "customer.h"
#include "employee.h"
#include "manager.h"
#include "store.h"
#include "util.h"
#include "wal.h"

#include <dirent.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *DATA_FILES[] = {
    ADMIN_FILE, MANAGER_FILE, EMPLOYEE_FILE, CUSTOMER_FILE,
    LOAN_FILE, FEEDBACK_FILE, TRANSACTION_FILE,
};
#define N_FILES (sizeof(DATA_FILES) / sizeof(DATA_FILES[0]))

static int file_is_empty(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0)
        return 1; /* doesn't exist yet */
    return st.st_size == 0;
}

/* Truncate a data file and its .seq sidecar (ids restart at 1). */
static void reset_file(const char *path)
{
    char seq[512];
    snprintf(seq, sizeof(seq), "%s.seq", path);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0)
        close(fd);
    fd = open(seq, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0)
        close(fd);
}

/* --force starts from scratch, so any journal left by a crashed
 * server must go too — otherwise it would be replayed onto the new data
 * at the next server start. */
static void remove_journals(void)
{
    DIR *d = opendir(WAL_DIR);
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        size_t n = strlen(e->d_name);
        if (n > 4 && strcmp(e->d_name + n - 4, ".wal") == 0) {
            char path[512];
            snprintf(path, sizeof(path), "%s/%s", WAL_DIR, e->d_name);
            unlink(path);
        }
    }
    closedir(d);
}

int main(int argc, char **argv)
{
    int force = (argc > 1 && strcmp(argv[1], "--force") == 0);

    mkdir(DATA_DIR, 0755);

    /* Never seed — let alone wipe — data a running server is using. */
    if (instance_lock(LOCK_FILE) == -1) {
        fprintf(stderr, "A server is running on %s/. Stop it first.\n", DATA_DIR);
        return 1;
    }

    if (force) {
        for (size_t i = 0; i < N_FILES; i++)
            reset_file(DATA_FILES[i]);
        remove_journals();
    }

    Table admins, managers, employees, customers, loans, feedback, transactions;
    if (table_open(&admins, ADMIN_FILE, sizeof(Admin), offsetof(Admin, admin_id)) < 0 ||
        table_open(&managers, MANAGER_FILE, sizeof(Manager), offsetof(Manager, manager_id)) < 0 ||
        table_open(&employees, EMPLOYEE_FILE, sizeof(Employee), offsetof(Employee, employee_id)) < 0 ||
        table_open(&customers, CUSTOMER_FILE, sizeof(Customer), offsetof(Customer, user_id)) < 0 ||
        table_open(&loans, LOAN_FILE, sizeof(Loan), offsetof(Loan, loan_id)) < 0 ||
        table_open(&feedback, FEEDBACK_FILE, sizeof(Feedback), offsetof(Feedback, feedback_id)) < 0 ||
        table_open(&transactions, TRANSACTION_FILE, sizeof(Transaction),
                   offsetof(Transaction, transaction_id)) < 0) {
        perror("table_open");
        return 1;
    }

    Table *all[] = { &admins, &managers, &employees, &customers, &loans, &feedback, &transactions };
    for (size_t i = 0; i < N_FILES; i++) {
        if (table_check_layout(all[i]) != 0) {
            fprintf(stderr, "%s was written by an older version (record size differs).\n"
                            "Run `make init FORCE=1` to reset all data.\n", DATA_FILES[i]);
            return 1;
        }
    }

    if (!force && !file_is_empty(ADMIN_FILE) && !file_is_empty(CUSTOMER_FILE)) {
        printf("Data files already exist and are non-empty - leaving them untouched "
               "(use `make init FORCE=1` to reset).\n");
        return 0;
    }

    int ok = 1;
    Admin a;
    if (admin_create(&admins, "Aditi", "Sharma", "admin123", &a) == 0)
        printf("Admin       #%d  Aditi Sharma       password: admin123\n", a.admin_id);
    else
        ok = 0;

    Manager m;
    if (manager_create(&managers, "Rohan", "Verma", "manager123", &m) == 0)
        printf("Manager     #%d  Rohan Verma        password: manager123\n", m.manager_id);
    else
        ok = 0;

    Employee e;
    if (employee_create(&employees, "Priya", "Nair", "employee123", &e) == 0)
        printf("Employee    #%d  Priya Nair         password: employee123\n", e.employee_id);
    else
        ok = 0;

    Customer c;
    if (customer_create(&customers, &transactions, "Asha", "Rao", "pass123", 500000, &c) == 0)
        printf("Customer    #%d  Asha Rao           password: pass123      balance: 5000.00\n", c.user_id);
    else
        ok = 0;
    if (customer_create(&customers, &transactions, "Ravi", "Kumar", "pass456", 250000, &c) == 0)
        printf("Customer    #%d  Ravi Kumar         password: pass456      balance: 2500.00\n", c.user_id);
    else
        ok = 0;

    for (size_t i = 0; i < N_FILES; i++)
        table_close(all[i]);
    wal_close();

    if (!ok) {
        fprintf(stderr, "Some sample accounts could not be created.\n");
        return 1;
    }
    printf("\nDone. Start the server with: bin/server\n");
    return 0;
}
