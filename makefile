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

SRC_DIR = src
BUILD_DIR = build
TEST_DIR = tests
TARGET = lyra

SRCS = $(shell find $(SRC_DIR) -name '*.c')
OBJS = $(SRCS:$(SRC_DIR)/%.c=$(BUILD_DIR)/%.o)

# Test configuration
TEST_SRCS = $(wildcard $(TEST_DIR)/*.c)
TEST_BINS = $(TEST_SRCS:$(TEST_DIR)/%.c=$(BUILD_DIR)/%)
LIB_OBJS = $(filter-out $(BUILD_DIR)/main.o, $(OBJS))

.PHONY: all clean install test bench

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
	cmake -DLYRA=$(CURDIR)/$(TARGET) -DWORK=$(CURDIR)/$(BUILD_DIR)/cli_process_test -P $(TEST_DIR)/cli_process_test.cmake

$(BUILD_DIR)/test_%: $(TEST_DIR)/test_%.c $(LIB_OBJS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< $(LIB_OBJS) -o $@ $(LDFLAGS) -lcheck -pthread -lm

# Allocation/time benchmark (bench/): `make bench && bench/run.sh build/lyra_bench`
BENCH_SRCS = $(wildcard bench/*.c)
bench: $(BUILD_DIR)/lyra_bench

$(BUILD_DIR)/lyra_bench: $(BENCH_SRCS) $(LIB_OBJS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -I$(SRC_DIR) $(BENCH_SRCS) $(LIB_OBJS) -o $@ $(LDFLAGS) -pthread -lm

clean:
	rm -rf $(BUILD_DIR) $(TARGET)

external/vcpkg/vcpkg:
	./external/vcpkg/bootstrap-vcpkg.sh

install: external/vcpkg/vcpkg
	./external/vcpkg/vcpkg install

run: $(TARGET)
	./$(TARGET)
