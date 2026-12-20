/*
 * bank_ui.h — server-side helpers shared by the four role menus
 * (menu_customer.c, menu_employee.c, menu_manager.c, menu_admin.c):
 * an output accumulator, validated prompts, and the generic menu loop.
 * Internal to the server; the client never sees this.
 */
#ifndef BANK_UI_H
#define BANK_UI_H

#include "bank.h"
#include "common.h"

#include <stddef.h>

/* ---- output accumulator ----
 * Text shown above the next menu (results, lists). Appends past the
 * end are dropped and replaced by a single "(output truncated)" note,
 * so a huge list can never overflow the client's receive buffer. */
#define MSG_CAP (BUF_SIZE - 1024) /* leave room for the menu itself */

typedef struct {
    char   buf[MSG_CAP];
    size_t used;
    int    truncated;
} Msg;

void msg_reset(Msg *m);
void msgf(Msg *m, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* ---- prompts ----
 * Each sends `prompt` (which may include a list shown above the actual
 * question) and reads one reply. Return: 0 = valid answer stored,
 * 1 = answer was invalid (nothing stored), -1 = client disconnected or
 * timed out — the caller must give up on the session immediately. */
int ask_line(int fd, const char *prompt, char *buf, size_t bufsize); /* trimmed; never "invalid" */
int ask_id(int fd, const char *prompt, int *out);                   /* positive int */
int ask_int_range(int fd, const char *prompt, int lo, int hi, int *out);
int ask_money(int fd, const char *prompt, money_t *out);            /* > 0, <= 2 decimals */
int ask_money_allow_zero(int fd, const char *prompt, money_t *out);
int ask_name(int fd, const char *prompt, char out[NAME_LEN]);
int ask_new_password(int fd, const char *prompt, char out[PASS_MAX + 1]);

/* Asks for new first/last names, showing the current ones; a blank
 * answer keeps the current value. Same return convention. */
int ask_new_names(int fd, const char *cur_first, const char *cur_last,
                  char first[NAME_LEN], char last[NAME_LEN]);

/* Writes the standard "invalid input" explanation for a field to m. */
void msg_invalid_money(Msg *m);
void msg_invalid_name(Msg *m);
void msg_invalid_password(Msg *m);

/* For ERR_UNFINISHED: the operation was recorded but could not be completed
 * yet. Says so (and not "nothing was changed"), so the user doesn't repeat it. */
void msg_unfinished(Msg *m);

/* ---- shared actions ---- */

typedef int (*change_pw_fn)(Table *t, int id, const char *old_pw, const char *new_pw);

/* Current + new + confirm password flow, then calls fn. -1 = disconnect. */
int do_change_password(BankCtx *ctx, int fd, Msg *m, Table *t, int id, int role, change_pw_fn fn);

/* Date-range prompt + transaction list for `customer_id`. -1 = disconnect. */
int do_show_history(BankCtx *ctx, int fd, Msg *m, int customer_id);

/* ---- the menu loop ---- */

typedef enum { SESSION_LOGOUT, SESSION_EXIT, SESSION_DISCONNECT } SessionEnd;

/* Handles one menu choice (never Logout/Exit — run_menu does those).
 * Returns 0 to show the menu again, -1 if the client disconnected. */
typedef int (*menu_handler)(BankCtx *ctx, int fd, int id, int choice, Msg *m);

typedef struct {
    int          role;
    const char  *menu_text;
    int          logout_opt;
    int          exit_opt;
    menu_handler handle;
} RoleMenu;

/* Shows the menu, reads a choice, dispatches, repeats. Before every
 * turn it re-checks that the logged-in account still exists and is
 * active, so a user who is deactivated, deleted, promoted or demoted
 * while logged in is signed out at their next action instead of
 * carrying on with a role they no longer have. */
SessionEnd run_menu(BankCtx *ctx, int fd, int id, const RoleMenu *menu);

extern const RoleMenu CUSTOMER_MENU;
extern const RoleMenu EMPLOYEE_MENU;
extern const RoleMenu MANAGER_MENU;
extern const RoleMenu ADMIN_MENU;

/* Shared by run_menu and login: 1 if (role, id) may use the system. */
int account_is_active(BankCtx *ctx, int role, int id);

#endif /* BANK_UI_H */
