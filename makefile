# ====================# wa-tor ecosystem simulation #====================
#
# Builds:
#   ecosystem          the program (src/main.c + libwator.a + libquadtree.a)
#   ecosystem-seq      sequential baseline: same sources built with
#                      -DWATOR_SEQUENTIAL (one worker, no threads, no sync)
#   test/wator/twator  the library tests
#   tools/genworld     random input worlds (see tools/genworld.c)
#
# Targets:
#   make             build everything
#   make test        build + run the tests
#   make tsan        rebuild with -fsanitize=thread and run the tests
#   make STATS=1     also print per-worker work / wait times to stderr
#                    (run `make clean` first when switching STATS on or off)
#   make REBALANCE=N recut the zones by animals every N generations
#                    (default 10, 0 = static zones; `make clean` first too)
#   make clean       remove build dirs and binaries

# Compiler and flags
CC      ?= gcc
CFLAGS  ?= -O2 -g
override CFLAGS  += -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -Ilib/wator/include -Ilib/quadtree/include -pthread
override LDFLAGS += -pthread
ifdef STATS
override CFLAGS  += -DWATOR_STATS
endif
ifdef REBALANCE
override CFLAGS  += -DWATOR_REBALANCE_EVERY=$(REBALANCE)
endif

# Directory structure
LIB      := lib/wator
LIB_SRCS := $(wildcard $(LIB)/src/*.c)
LIB_OBJS := $(LIB_SRCS:$(LIB)/src/%.c=$(LIB)/build/%.o)
LIB_BIN  := $(LIB)/build/libwator.a
QT       := lib/quadtree
QT_SRCS  := $(wildcard $(QT)/src/*.c)
QT_OBJS  := $(QT_SRCS:$(QT)/src/%.c=$(QT)/build/%.o)
QT_BIN   := $(QT)/build/libquadtree.a
HEADERS  := $(wildcard $(LIB)/include/*.h $(QT)/include/*.h)
TEST_SRC := test/wator/twator.c
TEST_BIN := $(TEST_SRC:.c=)

.PHONY: all test tsan clean

all: ecosystem ecosystem-seq $(TEST_BIN) tools/genworld

# Compiled straight from the sources: its objects differ from libwator.a's.
ecosystem-seq: src/main.c $(LIB_SRCS) $(QT_SRCS) $(HEADERS)
	$(CC) $(CFLAGS) -DWATOR_SEQUENTIAL src/main.c $(LIB_SRCS) $(QT_SRCS) -o $@ $(LDFLAGS)

ecosystem: src/main.c $(LIB_BIN) $(QT_BIN)
	$(CC) $(CFLAGS) $< $(LIB_BIN) $(QT_BIN) -o $@ $(LDFLAGS)

$(LIB_BIN): $(LIB_OBJS)
	ar rcs $@ $^

$(LIB)/build/%.o: $(LIB)/src/%.c $(HEADERS) | $(LIB)/build
	$(CC) $(CFLAGS) -c $< -o $@

$(LIB)/build:
	mkdir -p $(LIB)/build

$(QT_BIN): $(QT_OBJS)
	ar rcs $@ $^

$(QT)/build/%.o: $(QT)/src/%.c $(HEADERS) | $(QT)/build
	$(CC) $(CFLAGS) -c $< -o $@

$(QT)/build:
	mkdir -p $(QT)/build

$(TEST_BIN): $(TEST_SRC) $(LIB_BIN) $(QT_BIN)
	$(CC) $(CFLAGS) $< $(LIB_BIN) $(QT_BIN) -o $@ $(LDFLAGS)

tools/genworld: tools/genworld.c $(LIB)/include/utils.h
	$(CC) $(CFLAGS) $< -o $@

test: $(TEST_BIN)
	./$(TEST_BIN)

# Rebuild from scratch with the thread sanitizer
tsan: clean
	$(MAKE) CFLAGS="-O1 -g -fsanitize=thread -Wno-attributes" LDFLAGS="-fsanitize=thread" all test

clean:
	rm -rf $(LIB)/build $(QT)/build test/wator/twator ecosystem ecosystem-seq tools/genworld
