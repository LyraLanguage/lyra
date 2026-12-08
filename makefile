CC = gcc

ifdef RELEASE
CFLAGS = -Wall -Wextra -std=gnu11 -O3 -DNDEBUG -flto -Ivcpkg_installed/x64-linux/include
LDFLAGS = -Lvcpkg_installed/x64-linux/lib -flto
STRIP = strip
else
CFLAGS = -Wall -Wextra -std=gnu11 -g -Ivcpkg_installed/x64-linux/include
LDFLAGS = -Lvcpkg_installed/x64-linux/lib
STRIP = @true
endif

# GC stress mode (`make test GC_STRESS=1`): collect before every allocation,
# to find missing GC roots. Builds into its own directory so normal and
# stress objects never mix.
ifdef GC_STRESS
CFLAGS += -DLYRA_GC_STRESS
BUILD_DIR = build-stress
# Check's per-test timeouts (4 s by default) are sized for normal builds.
export CK_TIMEOUT_MULTIPLIER = 20
# Its own executable too, so a later plain `make test` can't pick up a
# stress binary that is newer than the normal objects.
TARGET = $(BUILD_DIR)/lyra
else
BUILD_DIR = build
TARGET = lyra
endif

SRC_DIR = src
TEST_DIR = tests

SRCS = $(shell find $(SRC_DIR) -name '*.c')
OBJS = $(SRCS:$(SRC_DIR)/%.c=$(BUILD_DIR)/%.o)

# Test configuration
TEST_SRCS = $(wildcard $(TEST_DIR)/*.c)
TEST_BINS = $(TEST_SRCS:$(TEST_DIR)/%.c=$(BUILD_DIR)/%)
LIB_OBJS = $(filter-out $(BUILD_DIR)/main.o, $(OBJS))
# Test binaries with a heavy tier (tests/test_support.h): `make test-heavy`
HEAVY_TEST_BINS = $(patsubst $(TEST_DIR)/%.c,$(BUILD_DIR)/%,$(shell grep -l TEST_TIER_HEAVY $(TEST_SRCS)))

.PHONY: all clean install test test-heavy bench

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(OBJS) -o $@ $(LDFLAGS) -lreplxx -lstdc++ -pthread -lm
	$(STRIP) $@

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)


# Test targets
test: $(TEST_BINS) $(TARGET)
	@for test in $(TEST_BINS); do \
		echo "Running $$test..."; \
		$$test || exit 1; \
	done
	@echo "Running CLI process tests..."
	cmake -DLYRA=$(CURDIR)/$(TARGET) -DWORK=$(CURDIR)/$(BUILD_DIR)/cli_process_test $(if $(GC_STRESS),-DGC_STRESS=ON) -P $(TEST_DIR)/cli_process_test.cmake

# Heavy tier: slow stress tests, skipped by `make test` (CI runs both)
test-heavy: $(HEAVY_TEST_BINS)
	@for test in $(HEAVY_TEST_BINS); do \
		echo "Running $$test --heavy..."; \
		$$test --heavy || exit 1; \
	done

$(BUILD_DIR)/test_%: $(TEST_DIR)/test_%.c $(TEST_DIR)/test_support.h $(LIB_OBJS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< $(LIB_OBJS) -o $@ $(LDFLAGS) -lcheck -pthread -lm

# Allocation/time benchmark (bench/): `make bench && bench/run.sh build/lyra_bench`
BENCH_SRCS = $(wildcard bench/*.c)
bench: $(BUILD_DIR)/lyra_bench

$(BUILD_DIR)/lyra_bench: $(BENCH_SRCS) $(LIB_OBJS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -I$(SRC_DIR) $(BENCH_SRCS) $(LIB_OBJS) -o $@ $(LDFLAGS) -pthread -lm

clean:
	rm -rf build build-stress lyra

external/vcpkg/vcpkg:
	./external/vcpkg/bootstrap-vcpkg.sh

install: external/vcpkg/vcpkg
	./external/vcpkg/vcpkg install

run: $(TARGET)
	./$(TARGET)
