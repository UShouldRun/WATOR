# ====================# wa-tor ecosystem simulation #====================
#
# Builds (the components keep their objects in lib/<name>/build):
#   ecosystem            the program, in the root (the course runs ./ecosystem):
#                        src/main.c on the components below
# and, in build/:
#   build/ecosystem-seq  sequential baseline: same sources built with
#                        -DWATOR_SEQUENTIAL (one worker, no threads, no sync)
#   build/twator         the library tests (test/wator/twator.c)
#   build/genworld       random input worlds (see tools/genworld.c)
#
# Components (lib/<name>/{include,src,build}, each a static lib<name>.a):
#   wator      the world and the simulation
#   quadtree   the occupancy and claims trees
#   wator_io   reading and writing worlds, text and binary
#   journal    the log (OdenJournal)
#
# Targets:
#   make             build everything
#   make test        build + run the tests
#   make tsan        rebuild with -fsanitize=thread and run the tests
#   make STATS=1     also print per-worker work / wait times to stderr
#                    (run `make clean` first when switching STATS on or off)
#   make REBALANCE=N recut the zones by animals every N generations
#                    (default 10, 0 = static zones; `make clean` first too)
#   make vendor      copy the user libraries into lib/vendor (see below)
#   make lab-zip     build/lab/: wator-lab.zip (only what the lab benchmark
#                    needs) and tools/lab_bench.sh, to rsync to the lab machine
#   make clean       remove build dirs and binaries
#
# User libraries (github.com/UShouldRun), for the journal: OdenJournal
# (logger) on CString8 (string8), on Arena-Allocator (alloc, also used by
# wator_io), CVector (vector) and CPair (pair), both header only. Used, in order:
#   1. lib/vendor, when it exists (committed with the repo);
#   2. the installed copies (`make install` in each repo), when the
#      compiler finds <logger/logger.h>;
#   3. otherwise the build clones the pinned commits into lib/vendor once
#      (needs git and network), as `make vendor` does.

# Compiler and flags
CC      ?= gcc
CFLAGS  ?= -O2 -g
# User libraries: name:repo:commit, in dependency order (see the top).
VENDOR    := lib/vendor
LIBS_GIT  := https://github.com/UShouldRun
USER_LIBS := alloc:Arena-Allocator:af99221 pair:CPair:afbdb07 vector:CVector:a8c56eb string8:CString8:d89c351 logger:OdenJournal:154adac
HAVE_SYS  := $(shell printf '\043include <logger/logger.h>\n' | $(CC) -E -x c - > /dev/null 2>&1 && echo 1)

ifneq ($(wildcard $(VENDOR)/include)$(if $(HAVE_SYS),,fetch),)
VENDOR_INC  := -I$(VENDOR)/include
VENDOR_OBJS := $(VENDOR)/build/alloc.o $(VENDOR)/build/string8.o $(VENDOR)/build/logger.o
USER_LINK   := $(VENDOR_OBJS)
DEPS        := $(VENDOR)/include
else
VENDOR_INC  :=
VENDOR_OBJS :=
USER_LINK   := -llogger -lstring8 -lalloc
DEPS        :=
endif

# Directory structure: the components, in link order (users first).
COMPONENTS := wator_io wator quadtree journal
COMP_INC   := $(COMPONENTS:%=-Ilib/%/include)
COMP_SRCS  := $(foreach c,$(COMPONENTS),$(wildcard lib/$(c)/src/*.c))
COMP_LIBS  := $(foreach c,$(COMPONENTS),lib/$(c)/build/lib$(c).a)
HEADERS    := $(foreach c,$(COMPONENTS),$(wildcard lib/$(c)/include/*.h))
TEST_SRC   := test/wator/twator.c
BUILD      := build
ECO        := ecosystem
ECO_SEQ    := $(BUILD)/ecosystem-seq
TEST_BIN   := $(BUILD)/twator
GENWORLD   := $(BUILD)/genworld

override CFLAGS  += -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror $(COMP_INC) $(VENDOR_INC) -pthread
override LDFLAGS += -pthread
ifdef STATS
override CFLAGS  += -DWATOR_STATS
endif
ifdef REBALANCE
override CFLAGS  += -DWATOR_REBALANCE_EVERY=$(REBALANCE)
endif

.PHONY: all test tsan clean vendor lab-zip

all: $(ECO) $(ECO_SEQ) $(TEST_BIN) $(GENWORLD)

# Compiled straight from the sources: its objects differ from the libraries'.
$(ECO_SEQ): src/main.c $(COMP_SRCS) $(HEADERS) $(VENDOR_OBJS) | $(BUILD) $(DEPS)
	$(CC) $(CFLAGS) -DWATOR_SEQUENTIAL src/main.c $(COMP_SRCS) -o $@ $(USER_LINK) $(LDFLAGS)

$(ECO): src/main.c $(COMP_LIBS) $(VENDOR_OBJS)
	$(CC) $(CFLAGS) $< $(COMP_LIBS) -o $@ $(USER_LINK) $(LDFLAGS)

# Each component: lib/<c>/src/*.c -> lib/<c>/build/*.o -> lib/<c>/build/lib<c>.a
define COMPONENT
lib/$(1)/build/lib$(1).a: $$(patsubst lib/$(1)/src/%.c,lib/$(1)/build/%.o,$$(wildcard lib/$(1)/src/*.c))
	ar rcs $$@ $$^

lib/$(1)/build/%.o: lib/$(1)/src/%.c $$(HEADERS) | $$(DEPS)
	@mkdir -p lib/$(1)/build
	$$(CC) $$(CFLAGS) -c $$< -o $$@
endef
$(foreach c,$(COMPONENTS),$(eval $(call COMPONENT,$(c))))

$(TEST_BIN): $(TEST_SRC) $(COMP_LIBS) $(VENDOR_OBJS) | $(BUILD)
	$(CC) $(CFLAGS) $< $(COMP_LIBS) -o $@ $(USER_LINK) $(LDFLAGS)

$(GENWORLD): tools/genworld.c lib/wator/include/utils.h lib/wator_io/include/wator_format.h | $(BUILD)
	$(CC) $(CFLAGS) $< -o $@

$(BUILD):
	mkdir -p $(BUILD)

# The user libraries, compiled from lib/vendor (not our code: their own
# warnings do not stop the build).
$(VENDOR)/build/%.o: | $(DEPS)
	mkdir -p $(VENDOR)/build
	$(CC) -O2 -g -std=gnu11 -I$(VENDOR)/include -I$(VENDOR)/include/$* -c $(VENDOR)/src/$*/$*.c -o $@

# Clones each library at its pinned commit and copies its headers (as
# installed: include/<name>/) and sources into lib/vendor, atomically.
$(VENDOR)/include:
	@set -e; tmp=$$(mktemp -d); trap 'rm -rf "$$tmp"' EXIT; \
	for lib in $(USER_LIBS); do \
	  name=$${lib%%:*}; rest=$${lib#*:}; repo=$${rest%%:*}; commit=$${rest#*:}; \
	  echo "vendor: $$name <- $(LIBS_GIT)/$$repo @ $$commit"; \
	  git clone -q $(LIBS_GIT)/$$repo.git "$$tmp/$$repo"; \
	  git -C "$$tmp/$$repo" checkout -q $$commit; \
	  mkdir -p "$$tmp/vendor/include/$$name" "$$tmp/vendor/src/$$name"; \
	  cp "$$tmp/$$repo"/include/*.h "$$tmp/vendor/include/$$name/"; \
	  if [ -d "$$tmp/$$repo/src" ]; then cp "$$tmp/$$repo"/src/*.c "$$tmp/vendor/src/$$name/"; fi; \
	done; \
	rm -rf $(VENDOR); mv "$$tmp/vendor" $(VENDOR)

vendor: $(VENDOR)/include

# What tools/lab_bench.sh needs to build and run, nothing else: the makefile,
# the sources (vendored libraries included), genworld, the script, the
# course inputs with their outputs, and .git (the run records its commit).
LAB := $(BUILD)/lab
lab-zip: | $(DEPS)
	rm -rf $(LAB) && mkdir -p $(LAB)/stage
	cp -r --parents .git makefile src $(COMPONENTS:%=lib/%/include) $(COMPONENTS:%=lib/%/src) \
	  $(VENDOR)/include $(VENDOR)/src tools/genworld.c tools/lab_bench.sh \
	  $(wildcard examples/input* examples/output*) $(LAB)/stage/
	cd $(LAB)/stage && zip -q -r ../wator-lab.zip .
	cp tools/lab_bench.sh $(LAB)/
	rm -rf $(LAB)/stage
	@echo "$(LAB)/wator-lab.zip: $$(du -h $(LAB)/wator-lab.zip | cut -f1); rsync $(LAB)/ to the lab machine"

test: $(TEST_BIN)
	./$(TEST_BIN)

# Rebuild from scratch with the thread sanitizer
tsan: clean
	$(MAKE) CFLAGS="-O1 -g -fsanitize=thread -Wno-attributes" LDFLAGS="-fsanitize=thread" all test

clean:
	rm -rf $(COMPONENTS:%=lib/%/build) $(VENDOR)/build $(BUILD) $(ECO)
