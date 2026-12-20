# LedgerD — Multi-Client Banking Server in C

**CS-513 System Software — Mini Project**

A multi-client bank server built entirely on POSIX system calls —
sockets, `fork()`, `fcntl()` record locking, POSIX threads, `mmap()` +
semaphores, and pipes — instead of higher-level library wrappers, so
that process management, file management, file locking, multithreading,
inter-process communication and synchronization are all demonstrated in
one working application with four distinct user roles.

## Overview

The system is a client/server application:

- A **server** process owns every account/loan/feedback/transaction
  record (flat files of fixed-size binary structs) and listens for TCP
  connections.
- Any number of **clients** connect concurrently — each is handled by
  its own forked server-side **process** — and log in as one of four
  roles: **Customer**, **Bank Employee**, **Manager**, or
  **Administrator**.
- Every account holder can only be logged in from one session at a
  time, enforced across processes with a shared-memory session table
  guarded by a POSIX semaphore.
- Every record that two sessions could touch at once (a balance, a
  loan, a feedback item) is protected by `fcntl()` byte-range locks —
  readers can overlap, writers get exclusive access.
- Every action is timestamped and appended to an audit log by a
  dedicated logging thread, fed over a pipe by every client-handling
  process.
- Passwords are stored as salted SHA-512 hashes, money as integer
  cents, and every number a user types is strictly validated.

## Features

### Customer
- Login (one session per account)
- View balance
- Deposit / withdraw money
- Transfer funds to another customer
- Apply for a loan · view my loans · repay a loan
- Add feedback
- View transaction history (optionally between two dates, with the
  running balance)
- Change password · Logout · Exit

### Bank Employee
- Login (one session per account)
- Add a new customer
- Modify customer details
- View loan applications assigned to them
- Approve or reject an assigned loan (approval disburses the funds)
- View a customer's transaction history (passbook)
- Change password · Logout · Exit

### Manager
- Login (one session per account)
- Activate / deactivate a customer account
- Assign a pending loan application to an employee
- Review customer feedback
- Bank report (deposits held, loans outstanding, loans by status, ...)
- Change password · Logout · Exit

### Administrator
- Login (one session per account)
- Add a new bank employee
- Delete an employee / delete a customer
- Modify customer or employee details
- Manage user roles: promote an employee to manager, demote a manager
  back to employee, add a manager directly
- List all users
- Change password · Logout · Exit

A role's session can **Logout** (returns to the role-selection screen on
the same connection, freeing its slot for someone else to log in as
that user) or **Exit** (closes the connection).

## How it works

### Architecture

```
                         ┌────────────────────────────────────────────┐
                         │              server (1 process)            │
 client ──TCP──▶ accept()│──fork()──▶ child #1 (one per connection)   │
 client ──TCP──▶ accept()│──fork()──▶ child #2 (one per connection)   │
 client ──TCP──▶ accept()│──fork()──▶ child #3 (one per connection)   │
                         │      │          │          │                │
                         │      ├── fcntl() record locks on data/*.dat │
                         │      ├── sem_wait/post on an mmap'd session │
                         │      │   table ("one session per user")     │
                         │      └── write() ──▶ pipe ──▶ logger thread │
                         │                                 │           │
                         │                                 ▼           │
                         │                          data/audit.log     │
                         └────────────────────────────────────────────┘
```

- **One process per client.** `fcntl()` locks belong to a process, not a
  thread, so `fork()` per connection is what makes locks actually block.
- **Flat files of fixed-size records**, one per entity under `data/`, read
  and written with raw `open`/`pread`/`pwrite`/`fcntl`. One generic module
  (`store.c`) does the locking and I/O; every entity is a thin wrapper.
- **Locking**: reads take a shared lock, writes an exclusive one held
  until the write is `fsync()`'d. Multi-record operations lock in a fixed
  order (e.g. transfers by ascending id), so deadlock can't happen.
- **One session per user**: a shared-memory table guarded by a process-shared
  semaphore, created before the first `fork()`. A second login is refused.
- **Audit trail**: every action goes down a pipe to one logger thread,
  which appends to `data/audit.log`. Small writes are atomic, so lines never mix.
- **Security**: salted SHA-512 password hashes; 3 wrong passwords lock the
  account for 60 s, even across reconnects; the client hides password input.
- **Money and ids**: integer cents and strict number parsing (`nan`, `1e5`,
  `12.345` are rejected). Ids are never reused.
- **Crash-safe**: multi-record operations (transfer, loan approval or
  assignment, promote/demote) are journaled and `fsync()`'d first, then applied; recovery finishes any cut short.
- **Robust sessions**: dead sessions are reclaimed, idle clients dropped
  after 5 min, shutdown is graceful, and a full server says "The server is busy".
- **Wire protocol**: strict lock-step turns (a text block, then `INPUT` or
  `BYE`), so the client stays generic and just prints what the server sends.

### Data flow example: a loan, start to finish

1. **Customer** applies for a loan → a new `Loan` record is appended,
   status `pending`.
2. **Manager** assigns it to an active employee → the loan's status
   becomes `assigned`, and the loan id is recorded on that employee's
   own `assigned_loans` list.
3. **Employee** reviews their assigned loans and approves or rejects
   it → on approval, the loan's status becomes `approved` and the
   amount is credited to the customer's balance in the same operation,
   recorded as a `loan_disbursed` transaction.
4. **Customer** sees the new balance and the transaction in their
   history.

### Project structure

```
miniproject/
├── Makefile               make, make init, make debug, make clean
├── include/
│   ├── common.h            Shared constants, every on-disk record layout, protocol codes
│   ├── util.h              Strict input parsing, money formatting, password hashing
│   ├── net.h                Socket block-protocol helpers
│   ├── store.h               Generic locked flat-file record store
│   ├── wal.h                 Write-ahead log for crash-safe multi-record operations
│   ├── session.h             Shared-memory + semaphore session registry and login lockout
│   ├── bank.h                Data files, audit log, login, connection loop
│   ├── bank_ui.h             Prompts and the menu loop shared by the four role menus
│   ├── loan.h / feedback.h / transaction.h    Entity data access
│   └── customer.h / employee.h / manager.h / admin.h    Role business logic
├── src/                   One .c per header above, plus:
│   ├── menu_customer.c / menu_employee.c / menu_manager.c / menu_admin.c
│   ├── server.c             main(): sockets, fork() loop, signals, logger thread
│   └── client.c             The interactive terminal client
└── data/                  Created at runtime: one .dat (+ .seq) per entity, audit.log, journal/
```

## Quick start

Requires Linux (or WSL) — the project relies on `fork()`, POSIX
sockets, `fcntl()` locking and `mmap()`, none of which exist natively on
Windows.

```bash
sudo apt install -y build-essential libcrypt-dev   # once
make                # build bin/server, bin/client, bin/init_data
make init            # seed data/ with one admin, one manager, one employee, two customers
./bin/server         # start the server (default port 5050; `./bin/server 6000` to change it)
./bin/client         # in another terminal: connect and pick a role (`./bin/client <ip> <port>` for another host)
```

Upgrading from the first version? The record layouts changed, so reset
the data once with `make init FORCE=1`.

Default sample logins created by `make init`:

| Role | ID | Password |
|---|---|---|
| Administrator | 1 | admin123 |
| Manager | 1 | manager123 |
| Bank Employee | 1 | employee123 |
| Customer | 1 | pass123 |
| Customer | 2 | pass456 |

## Testing checklist

Every menu option, as a checklist. State builds up across roles (a loan
has to be applied for before a manager can assign it, assigned before an
employee can decide it, and so on), so testing roughly in this order
covers every feature with the fewest logins:

1. **Setup** — `make` → `make init` → `./bin/server` → connect a client.
2. **Customer** (login `1` / `pass123`) — balance, deposit, withdraw,
   apply for a loan, add feedback, view history, logout.
3. **Manager** (`1` / `manager123`) — assign the pending loan to
   employee `1`, review the pending feedback, deactivate/reactivate
   customer `2`, bank report.
4. **Employee** (`1` / `employee123`) — view assigned loans, approve
   the loan (check the customer's balance/history afterward), add a
   new customer, modify a customer's details, view a customer's
   passbook.
5. **Customer** again — view my loans (approved), repay part of the
   loan, history between two dates.
6. **Admin** (`1` / `admin123`) — add an employee, add a manager, list
   all users, modify customer/employee details, delete an employee,
   promote an employee to manager, demote a manager to employee, delete
   a customer.
7. **Cross-cutting** — change password (any role), logout vs. exit,
   session lock, login lockout, transfer funds, invalid input.

### Customer menu
- [ ] `1` View Balance — shows balance and outstanding loan
- [ ] `2` Deposit Money — balance increases, appears in history as `deposit`; `nan`, `-5`, `1e5`, `12.345` are rejected
- [ ] `3` Withdraw Money — balance decreases; rejected if amount > balance
- [ ] `4` Transfer Funds — sender debited, recipient credited; rejected for an unknown destination id, your own id, or an inactive account
- [ ] `5` Apply for a Loan — creates a loan, status `pending`
- [ ] `6` View My Loans — every application with its status, plus the outstanding loan balance
- [ ] `7` Repay Loan — reduces balance and outstanding loan; rejected if more than either
- [ ] `8` Change Password — old password required, new one typed twice (hidden); works on next login
- [ ] `9` Add Feedback — creates a feedback entry, status `pending`
- [ ] `10` View Transaction History — blank dates for everything, or a date range; shows the balance after each entry
- [ ] `11` Logout — returns to the role-selection screen (same connection, can log in again)
- [ ] `12` Exit — closes the connection

### Bank Employee menu
- [ ] `1` Add New Customer — new customer id printed, can log in immediately; opening deposit appears in their history
- [ ] `2` Modify Customer Details — shows current name, blank keeps it
- [ ] `3` View Assigned Loan Applications — lists only loans assigned to this employee
- [ ] `4` Approve/Reject a Loan — approve credits the customer's balance and logs a `loan_disbursed` transaction; reject does not; refused if the loan isn't assigned to this employee, or if the customer's account is inactive (loan stays unchanged)
- [ ] `5` View Customer Transactions (Passbook) — any customer's history by id, optional date range
- [ ] `6` Change Password
- [ ] `7` Logout
- [ ] `8` Exit

### Manager menu
- [ ] `1` Activate/Deactivate Customer Account — deactivated customer is refused at login, and signed out at their next action if logged in
- [ ] `2` Assign Loan Application to an Employee — shows pending loans and active employees *before* asking; rejected for an inactive employee or one whose list is full
- [ ] `3` Review Customer Feedback — shows pending feedback first, then marks one reviewed
- [ ] `4` Bank Report — customers, deposits held, loans outstanding, loans by status, employees, feedback
- [ ] `5` Change Password
- [ ] `6` Logout
- [ ] `7` Exit

### Administrator menu
- [ ] `1` Add New Bank Employee — new employee id printed
- [ ] `2` Delete Employee — soft delete; can no longer log in; their undecided loans go back to pending
- [ ] `3` Modify Customer Details
- [ ] `4` Modify Employee Details
- [ ] `5` Delete Customer — soft delete; deleted customer can no longer log in
- [ ] `6` Promote Employee to Manager — moves to managers.dat with a new manager id, same password; undecided loans go back to pending
- [ ] `7` Demote Manager to Employee — mirror image of promote
- [ ] `8` Add New Manager
- [ ] `9` List All Users — every admin, manager, employee and customer
- [ ] `10` Change Password
- [ ] `11` Logout
- [ ] `12` Exit

### Cross-cutting behavior
- [ ] Wrong password 3 times disconnects with "Too many failed attempts" — and the account then stays locked for 60 s, even from a new connection
- [ ] Logging in as the same user from a second client while the first session is still open is refused ("already logged in from another session")
- [ ] Logout frees that session slot immediately — a second login as the same user succeeds right after
- [ ] Killing a session's server process (`kill -9 <child pid>`) frees its slot too
- [ ] Passwords aren't shown while typing, and `data/*.dat` contains no plaintext passwords
- [ ] A client idle for 5 minutes is disconnected with a message
- [ ] When the server has no free child slot (1024 children), a new client is told "The server is busy" and disconnected, and a slot freed later can be used again
- [ ] `Ctrl+C` on the server: connected clients see "The server is shutting down"
- [ ] `tail -f data/audit.log` shows a line for every login, failed login, logout and mutating action while you test

## Author

Naboday Mete — IIITB, Semester 1

---

