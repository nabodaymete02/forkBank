/*
 * common.h — shared constants, on-disk record layouts and protocol codes
 * used by every module. Keeping every struct in one header guarantees
 * the server's file-I/O code and the wire protocol agree on layout, and
 * that server.c and client.c agree on every menu option number.
 */
#ifndef COMMON_H
#define COMMON_H

#include <stdint.h>

#define SERVER_PORT      5050
#define BACKLOG          16
#define BUF_SIZE         16384
#define LINE_SIZE        256

#define NAME_LEN         50
#define HASH_LEN         128   /* stored crypt() hash, e.g. "$6$salt$..." (~106 chars) */
#define PASS_MIN         4     /* plaintext password length limits (input only, */
#define PASS_MAX         64    /* never stored)                                 */
#define STATUS_LEN       16
#define MSG_LEN          200
#define TYPE_LEN         16
#define TS_LEN           32

#define MAX_ASSIGNED_LOANS 64
#define MAX_SESSIONS       128
#define MAX_LOGIN_TRACK    256  /* per-account failed-login records (session.h) */

/* Seconds a client may sit idle at a prompt before the server drops
 * the connection (frees the process and the session slot). */
#ifndef CLIENT_IDLE_TIMEOUT
#define CLIENT_IDLE_TIMEOUT 300
#endif

/* Returned (instead of -3) by an operation whose journal reached the disk
 * but whose changes could not all be applied: it has NOT simply failed -
 * recovery will finish it, so the caller must not tell the user that
 * nothing happened (see wal.h). */
#define ERR_UNFINISHED  -6

/* ---- money ----
 * All amounts are stored as an integer number of paise/cents, never as
 * floating point: 0.1 + 0.2 is exactly 0.3 in integer cents but not in
 * binary floating point, and an integer can never become NaN or Inf. */
typedef int64_t money_t;
#define MONEY_MAX_TXN    100000000000LL  /* 1,000,000,000.00 per operation */
#define MONEY_MAX_TOTAL  (MONEY_MAX_TXN * 1000)  /* cap on any balance */

/* All data files live relative to the directory the server is started
 * from (see README/FAQ — always run the server from the project root). */
#define DATA_DIR           "data"
#define LOCK_FILE          DATA_DIR "/server.lock"  /* single-instance lock (util.h) */
#define ADMIN_FILE          "data/admins.dat"
#define MANAGER_FILE        "data/managers.dat"
#define EMPLOYEE_FILE       "data/employees.dat"
#define CUSTOMER_FILE       "data/customers.dat"
#define LOAN_FILE           "data/loans.dat"
#define FEEDBACK_FILE       "data/feedback.dat"
#define TRANSACTION_FILE    "data/transactions.dat"
#define AUDIT_LOG           "data/audit.log"

/* End-of-block sentinel line. The server sends whole "blocks" of text
 * (a menu, a message) terminated by this line so the client knows where
 * one logical message ends, even if TCP delivers it across several
 * read() calls. */
#define MSG_END            "<<END>>"

/* Failed logins allowed per account (across ALL connections) before the
 * account is locked for LOGIN_LOCK_SECONDS. Each connection is also
 * closed after this many failures. */
#define LOGIN_MAX_ATTEMPTS 3
#define LOGIN_LOCK_SECONDS 60

/* ---- roles (first thing the client sends after connecting) ---- */
#define ROLE_CUSTOMER 1
#define ROLE_EMPLOYEE 2
#define ROLE_MANAGER  3
#define ROLE_ADMIN    4

/* ---- status strings (kept as plain C strings, compared with strcmp) ---- */
#define STATUS_ACTIVE     "active"
#define STATUS_INACTIVE   "inactive"

#define LOAN_PENDING       "pending"
#define LOAN_ASSIGNED      "assigned"
#define LOAN_APPROVED      "approved"
#define LOAN_REJECTED      "rejected"

#define FEEDBACK_PENDING   "pending"
#define FEEDBACK_REVIEWED  "reviewed"

/* ---- transaction types ---- */
#define TXN_DEPOSIT        "deposit"
#define TXN_WITHDRAW       "withdraw"
#define TXN_TRANSFER_IN    "transfer_in"
#define TXN_TRANSFER_OUT   "transfer_out"
#define TXN_LOAN_DISBURSED "loan_disbursed"
#define TXN_LOAN_REPAYMENT "loan_repayment"
#define TXN_OPENING        "opening"

/* ---- customer menu ---- */
#define CUST_OPT_BALANCE       1
#define CUST_OPT_DEPOSIT       2
#define CUST_OPT_WITHDRAW      3
#define CUST_OPT_TRANSFER      4
#define CUST_OPT_APPLY_LOAN    5
#define CUST_OPT_VIEW_LOANS    6
#define CUST_OPT_REPAY_LOAN    7
#define CUST_OPT_CHANGE_PASS   8
#define CUST_OPT_ADD_FEEDBACK  9
#define CUST_OPT_VIEW_HISTORY  10
#define CUST_OPT_LOGOUT        11
#define CUST_OPT_EXIT          12

/* ---- employee menu ---- */
#define EMP_OPT_ADD_CUSTOMER      1
#define EMP_OPT_MODIFY_CUSTOMER   2
#define EMP_OPT_VIEW_ASSIGNED     3
#define EMP_OPT_PROCESS_LOAN      4
#define EMP_OPT_VIEW_CUST_TXNS    5
#define EMP_OPT_CHANGE_PASS       6
#define EMP_OPT_LOGOUT            7
#define EMP_OPT_EXIT              8

/* ---- manager menu ---- */
#define MGR_OPT_SET_CUST_STATUS  1
#define MGR_OPT_ASSIGN_LOAN      2
#define MGR_OPT_REVIEW_FEEDBACK  3
#define MGR_OPT_REPORT           4
#define MGR_OPT_CHANGE_PASS      5
#define MGR_OPT_LOGOUT           6
#define MGR_OPT_EXIT             7

/* ---- admin menu ---- */
#define ADM_OPT_ADD_EMPLOYEE      1
#define ADM_OPT_DELETE_EMPLOYEE   2
#define ADM_OPT_MODIFY_CUSTOMER   3
#define ADM_OPT_MODIFY_EMPLOYEE   4
#define ADM_OPT_DELETE_CUSTOMER   5
#define ADM_OPT_PROMOTE           6
#define ADM_OPT_DEMOTE            7
#define ADM_OPT_ADD_MANAGER       8
#define ADM_OPT_LIST_USERS        9
#define ADM_OPT_CHANGE_PASS       10
#define ADM_OPT_LOGOUT            11
#define ADM_OPT_EXIT              12

/* ---- fixed-size on-disk records ----
 * Every record in a given file is exactly sizeof(that struct) bytes, so
 * record position `i` (assigned when scanning, see store.h) lives at
 * byte offset i * sizeof(struct). That arithmetic is what lets store.c
 * byte-range lock a single record with fcntl().
 *
 * `password` holds a salted SHA-512 crypt() hash, never the plaintext. */

typedef struct {
    int  admin_id;
    char first_name[NAME_LEN];
    char last_name[NAME_LEN];
    char password[HASH_LEN];
} Admin;

typedef struct {
    int  manager_id;
    char first_name[NAME_LEN];
    char last_name[NAME_LEN];
    char password[HASH_LEN];
} Manager;

typedef struct {
    int  employee_id;
    char first_name[NAME_LEN];
    char last_name[NAME_LEN];
    char password[HASH_LEN];
    char status[STATUS_LEN];              /* active | inactive */
    int  assigned_loans[MAX_ASSIGNED_LOANS]; /* loans awaiting this employee's decision */
    int  loan_count;
} Employee;

typedef struct {
    int     user_id;
    char    first_name[NAME_LEN];
    char    last_name[NAME_LEN];
    char    password[HASH_LEN];
    money_t balance;
    money_t loan;                         /* outstanding loan principal */
    char    status[STATUS_LEN];           /* active | inactive */
} Customer;

typedef struct {
    int     loan_id;
    int     user_id;                      /* applicant (Customer.user_id) */
    money_t amount;
    char    status[STATUS_LEN];           /* pending|assigned|approved|rejected */
    int     assigned_employee_id;         /* 0 = unassigned */
} Loan;

typedef struct {
    int  feedback_id;
    int  customer_id;
    char message[MSG_LEN];
    char status[STATUS_LEN];              /* pending | reviewed */
} Feedback;

typedef struct {
    int     transaction_id;
    int     customer_id;
    char    type[TYPE_LEN];               /* see TXN_* above */
    money_t amount;
    money_t balance_after;                /* customer's balance right after this entry */
    int     ref_id;                       /* loan id / counterparty customer id, 0 = none */
    char    timestamp[TS_LEN];
} Transaction;

#endif /* COMMON_H */
