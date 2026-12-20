CC      = gcc
WARN    = -Wall -Wextra -Wshadow -Wpointer-arith -Wformat=2
CFLAGS  = $(WARN) -std=gnu11 -Iinclude -g $(EXTRA_CFLAGS)
LDFLAGS = -lpthread -lcrypt $(EXTRA_LDFLAGS)

SRC     = src
BIN     = bin
OBJDIR  = build

HEADERS = $(wildcard include/*.h)

# Data access + business logic, shared by the server and init_data.
CORE_OBJS = $(OBJDIR)/store.o $(OBJDIR)/wal.o $(OBJDIR)/util.o $(OBJDIR)/customer.o $(OBJDIR)/employee.o \
            $(OBJDIR)/manager.o $(OBJDIR)/admin.o $(OBJDIR)/loan.o $(OBJDIR)/feedback.o \
            $(OBJDIR)/transaction.o

# Server-only: networking, sessions, login and the four role menus.
SERVER_OBJS = $(OBJDIR)/server.o $(OBJDIR)/bank.o $(OBJDIR)/bank_ui.o $(OBJDIR)/net.o \
              $(OBJDIR)/session.o $(OBJDIR)/menu_customer.o $(OBJDIR)/menu_employee.o \
              $(OBJDIR)/menu_manager.o $(OBJDIR)/menu_admin.o

.PHONY: all clean init run-server run-client debug

all: $(BIN)/server $(BIN)/client $(BIN)/init_data

$(OBJDIR) $(BIN):
	mkdir -p $@

$(OBJDIR)/%.o: $(SRC)/%.c $(HEADERS) | $(OBJDIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BIN)/server: $(SERVER_OBJS) $(CORE_OBJS) | $(BIN)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(BIN)/client: $(OBJDIR)/client.o $(OBJDIR)/net.o | $(BIN)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(BIN)/init_data: $(OBJDIR)/init_data.o $(CORE_OBJS) | $(BIN)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

# Create the data files (safe to re-run; use `make init FORCE=1` to reset)
init: $(BIN)/init_data
ifeq ($(FORCE),1)
	./$(BIN)/init_data --force
else
	./$(BIN)/init_data
endif

run-server: $(BIN)/server
	./$(BIN)/server

run-client: $(BIN)/client
	./$(BIN)/client

# Same programs built with AddressSanitizer + UndefinedBehaviorSanitizer
# into bin/debug/, for hunting memory errors: `make debug`, then run
# bin/debug/server as usual.
debug:
	$(MAKE) OBJDIR=build/debug BIN=bin/debug \
	    EXTRA_CFLAGS="-O1 -fno-omit-frame-pointer -fsanitize=address,undefined" \
	    EXTRA_LDFLAGS="-fsanitize=address,undefined" \
	    bin/debug/server bin/debug/client bin/debug/init_data

clean:
	rm -rf $(OBJDIR) $(BIN)
