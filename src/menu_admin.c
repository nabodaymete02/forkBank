/* menu_admin.c — the Administrator role's menu. */
#include "bank_ui.h"

#include "admin.h"
#include "util.h"

#include <stdio.h>
#include <string.h>

/* Name + password prompts shared by "add employee" and "add manager". */
static int ask_new_person(int fd, Msg *m, const char *what,
                          char first[NAME_LEN], char last[NAME_LEN], char pw[PASS_MAX + 1])
{
    char p1[LINE_SIZE], p2[LINE_SIZE];
    snprintf(p1, sizeof(p1), "%s first name: ", what);
    snprintf(p2, sizeof(p2), "%s last name: ", what);
    int rc;
    if ((rc = ask_name(fd, p1, first)) != 0 || (rc = ask_name(fd, p2, last)) != 0) {
        if (rc > 0) msg_invalid_name(m);
        return rc;
    }
    if ((rc = ask_new_password(fd, "Set initial password: ", pw)) != 0) {
        if (rc > 0) msg_invalid_password(m);
        return rc;
    }
    return 0;
}

static int add_employee(BankCtx *ctx, int fd, int id, Msg *m)
{
    char first[NAME_LEN], last[NAME_LEN], pw[PASS_MAX + 1];
    int rc = ask_new_person(fd, m, "Employee", first, last, pw);
    if (rc != 0)
        return rc < 0 ? -1 : 0;
    Employee emp;
    if (admin_add_employee(&ctx->employees, first, last, pw, &emp) == 0) {
        bank_log_audit(ctx, "ADD_EMPLOYEE by_admin=%d employee=%d", id, emp.employee_id);
        msgf(m, "Employee created with ID #%d.\n\n", emp.employee_id);
    } else {
        msgf(m, "Could not create employee.\n\n");
    }
    return 0;
}

static int add_manager(BankCtx *ctx, int fd, int id, Msg *m)
{
    char first[NAME_LEN], last[NAME_LEN], pw[PASS_MAX + 1];
    int rc = ask_new_person(fd, m, "Manager", first, last, pw);
    if (rc != 0)
        return rc < 0 ? -1 : 0;
    Manager mgr;
    if (admin_add_manager(&ctx->managers, first, last, pw, &mgr) == 0) {
        bank_log_audit(ctx, "ADD_MANAGER by_admin=%d manager=%d", id, mgr.manager_id);
        msgf(m, "Manager created with ID #%d.\n\n", mgr.manager_id);
    } else {
        msgf(m, "Could not create manager.\n\n");
    }
    return 0;
}

/* Prompts for an id; on an invalid one writes a message. Same return
 * convention as ask_id(). */
static int ask_target(int fd, Msg *m, const char *prompt, const char *what, int *out)
{
    int rc = ask_id(fd, prompt, out);
    if (rc > 0)
        msgf(m, "Invalid %s ID.\n\n", what);
    return rc;
}

static int delete_employee(BankCtx *ctx, int fd, int id, Msg *m)
{
    int eid, returned = 0;
    int rc = ask_target(fd, m, "Employee ID to delete: ", "employee", &eid);
    if (rc != 0)
        return rc < 0 ? -1 : 0;
    rc = admin_delete_employee(&ctx->employees, &ctx->loans, eid, &returned);
    if (rc == 0) {
        bank_log_audit(ctx, "DELETE_EMPLOYEE by_admin=%d employee=%d loans_returned=%d", id, eid, returned);
        msgf(m, "Employee #%d deactivated.", eid);
        if (returned > 0)
            msgf(m, " %d undecided loan(s) returned to the pending queue.", returned);
        msgf(m, "\n\n");
    } else if (rc == -1) {
        msgf(m, "Employee #%d not found.\n\n", eid);
    } else {
        msgf(m, "Delete failed (server error).\n\n");
    }
    return 0;
}

static int delete_customer(BankCtx *ctx, int fd, int id, Msg *m)
{
    int cid;
    int rc = ask_target(fd, m, "Customer ID to delete: ", "customer", &cid);
    if (rc != 0)
        return rc < 0 ? -1 : 0;
    rc = admin_delete_customer(&ctx->customers, cid);
    if (rc == 0) {
        bank_log_audit(ctx, "DELETE_CUSTOMER by_admin=%d customer=%d", id, cid);
        msgf(m, "Customer #%d deactivated.\n\n", cid);
    } else if (rc == -1) {
        msgf(m, "Customer #%d not found.\n\n", cid);
    } else {
        msgf(m, "Delete failed (server error).\n\n");
    }
    return 0;
}

static int modify_customer(BankCtx *ctx, int fd, int id, Msg *m)
{
    int cid;
    int rc = ask_target(fd, m, "Customer ID to modify: ", "customer", &cid);
    if (rc != 0)
        return rc < 0 ? -1 : 0;
    Customer cur;
    if (customer_find(&ctx->customers, cid, &cur, NULL) != 0) {
        msgf(m, "Customer #%d not found.\n\n", cid);
        return 0;
    }
    char first[NAME_LEN], last[NAME_LEN];
    rc = ask_new_names(fd, cur.first_name, cur.last_name, first, last);
    if (rc != 0) {
        if (rc > 0) msg_invalid_name(m);
        return rc < 0 ? -1 : 0;
    }
    if (admin_update_customer_details(&ctx->customers, cid, first, last) == 0) {
        bank_log_audit(ctx, "MODIFY_CUSTOMER by_admin=%d customer=%d", id, cid);
        msgf(m, "Customer #%d updated.\n\n", cid);
    } else {
        msgf(m, "Update failed.\n\n");
    }
    return 0;
}

static int modify_employee(BankCtx *ctx, int fd, int id, Msg *m)
{
    int eid;
    int rc = ask_target(fd, m, "Employee ID to modify: ", "employee", &eid);
    if (rc != 0)
        return rc < 0 ? -1 : 0;
    Employee cur;
    if (employee_find(&ctx->employees, eid, &cur, NULL) != 0) {
        msgf(m, "Employee #%d not found.\n\n", eid);
        return 0;
    }
    char first[NAME_LEN], last[NAME_LEN];
    rc = ask_new_names(fd, cur.first_name, cur.last_name, first, last);
    if (rc != 0) {
        if (rc > 0) msg_invalid_name(m);
        return rc < 0 ? -1 : 0;
    }
    if (admin_update_employee_details(&ctx->employees, eid, first, last) == 0) {
        bank_log_audit(ctx, "MODIFY_EMPLOYEE by_admin=%d employee=%d", id, eid);
        msgf(m, "Employee #%d updated.\n\n", eid);
    } else {
        msgf(m, "Update failed.\n\n");
    }
    return 0;
}

static int promote(BankCtx *ctx, int fd, int id, Msg *m)
{
    int eid, returned = 0;
    int rc = ask_target(fd, m, "Employee ID to promote to Manager: ", "employee", &eid);
    if (rc != 0)
        return rc < 0 ? -1 : 0;
    Manager mgr;
    rc = admin_promote_to_manager(&ctx->employees, &ctx->managers, &ctx->loans, eid, &mgr, &returned);
    if (rc == 0) {
        bank_log_audit(ctx, "PROMOTE by_admin=%d employee=%d new_manager=%d", id, eid, mgr.manager_id);
        msgf(m, "Employee #%d promoted to Manager #%d (same password).", eid, mgr.manager_id);
        if (returned > 0)
            msgf(m, " %d undecided loan(s) returned to the pending queue.", returned);
        msgf(m, "\n\n");
    } else if (rc == -1) {
        msgf(m, "Employee #%d not found.\n\n", eid);
    } else if (rc == -2) {
        msgf(m, "Employee #%d is not active.\n\n", eid);
    } else if (rc == ERR_UNFINISHED) {
        msg_unfinished(m);
    } else {
        msgf(m, "Promotion failed (server error); employee #%d is unchanged.\n\n", eid);
    }
    return 0;
}

static int demote(BankCtx *ctx, int fd, int id, Msg *m)
{
    int mid;
    int rc = ask_target(fd, m, "Manager ID to demote to Employee: ", "manager", &mid);
    if (rc != 0)
        return rc < 0 ? -1 : 0;
    Employee emp;
    rc = admin_demote_to_employee(&ctx->managers, &ctx->employees, mid, &emp);
    if (rc == 0) {
        bank_log_audit(ctx, "DEMOTE by_admin=%d manager=%d new_employee=%d", id, mid, emp.employee_id);
        msgf(m, "Manager #%d demoted to Employee #%d (same password).\n\n", mid, emp.employee_id);
    } else if (rc == -1) {
        msgf(m, "Manager #%d not found.\n\n", mid);
    } else if (rc == ERR_UNFINISHED) {
        msg_unfinished(m);
    } else {
        msgf(m, "Demotion failed (server error); manager #%d is unchanged.\n\n", mid);
    }
    return 0;
}

static int list_users(BankCtx *ctx, Msg *m)
{
    off_t cursor;
    char a[32], b[32];

    msgf(m, "Administrators:\n");
    Admin ad;
    cursor = 0;
    while (table_scan(&ctx->admins, &cursor, &ad) == 1)
        msgf(m, "  #%-5d %s %s\n", ad.admin_id, ad.first_name, ad.last_name);

    msgf(m, "Managers:\n");
    Manager mg;
    cursor = 0;
    while (table_scan(&ctx->managers, &cursor, &mg) == 1)
        msgf(m, "  #%-5d %s %s\n", mg.manager_id, mg.first_name, mg.last_name);

    msgf(m, "Employees:\n");
    Employee e;
    cursor = 0;
    while (table_scan(&ctx->employees, &cursor, &e) == 1)
        msgf(m, "  #%-5d %-15s %-15s %-8s loans waiting: %d\n", e.employee_id,
             e.first_name, e.last_name, e.status, e.loan_count);

    msgf(m, "Customers:\n");
    Customer c;
    cursor = 0;
    while (table_scan(&ctx->customers, &cursor, &c) == 1)
        msgf(m, "  #%-5d %-15s %-15s %-8s balance %14s  loan %14s\n", c.user_id, c.first_name,
             c.last_name, c.status, fmt_money(a, sizeof(a), c.balance), fmt_money(b, sizeof(b), c.loan));
    msgf(m, "\n");
    return 0;
}

static int handle(BankCtx *ctx, int fd, int id, int choice, Msg *m)
{
    switch (choice) {
    case ADM_OPT_ADD_EMPLOYEE:    return add_employee(ctx, fd, id, m);
    case ADM_OPT_DELETE_EMPLOYEE: return delete_employee(ctx, fd, id, m);
    case ADM_OPT_MODIFY_CUSTOMER: return modify_customer(ctx, fd, id, m);
    case ADM_OPT_MODIFY_EMPLOYEE: return modify_employee(ctx, fd, id, m);
    case ADM_OPT_DELETE_CUSTOMER: return delete_customer(ctx, fd, id, m);
    case ADM_OPT_PROMOTE:         return promote(ctx, fd, id, m);
    case ADM_OPT_DEMOTE:          return demote(ctx, fd, id, m);
    case ADM_OPT_ADD_MANAGER:     return add_manager(ctx, fd, id, m);
    case ADM_OPT_LIST_USERS:      return list_users(ctx, m);
    case ADM_OPT_CHANGE_PASS:
        return do_change_password(ctx, fd, m, &ctx->admins, id, ROLE_ADMIN, admin_change_password);
    default:
        msgf(m, "Invalid choice.\n\n");
        return 0;
    }
}

const RoleMenu ADMIN_MENU = {
    ROLE_ADMIN,
    "---- Administrator Menu ----\n"
    " 1) Add New Bank Employee\n"
    " 2) Delete Employee\n"
    " 3) Modify Customer Details\n"
    " 4) Modify Employee Details\n"
    " 5) Delete Customer\n"
    " 6) Promote Employee to Manager\n"
    " 7) Demote Manager to Employee\n"
    " 8) Add New Manager\n"
    " 9) List All Users\n"
    "10) Change Password\n"
    "11) Logout\n"
    "12) Exit\n"
    "Enter choice: ",
    ADM_OPT_LOGOUT,
    ADM_OPT_EXIT,
    handle,
};
