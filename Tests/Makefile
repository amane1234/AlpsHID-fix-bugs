# Host tests for AlpsHID/AlpsProtocol.h (the same code the kext runs).
#
#   make test                 unit tests under AddressSanitizer and UBSan
#   make fuzz                 build the libFuzzer targets
#   make run-fuzz             run every fuzzer for FUZZ_SECONDS (default 60) on the corpus in corpus/<target>
#
# Needs clang with libFuzzer for the fuzz targets (Linux: clang + libclang-rt-dev, macOS: Homebrew llvm;
# Apple's clang has no libFuzzer). The unit tests build with any C11 compiler.

ifeq ($(origin CC),default)
CC := clang
endif
FUZZ_SECONDS ?= 60
SRC_DIR := ../AlpsHID
BUILD := build

CFLAGS := -std=c11 -O1 -g -Wall -Wextra -Werror -I$(SRC_DIR)
SANITIZE := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
HEADERS := $(SRC_DIR)/AlpsProtocol.h $(SRC_DIR)/AlpsCore.h FakePlatform.h

FUZZERS := fuzz_input_report fuzz_feature_reply fuzz_core

RUST_DIR := ../AlpsCoreRust
RUST_OBJ := $(RUST_DIR)/target/obj/alps_core-test-exports.o
RBUILD := build-rust

.PHONY: test test-rust rust-object fuzz run-fuzz clean

test: $(BUILD)/unit $(BUILD)/core
	./$(BUILD)/unit
	./$(BUILD)/core

$(BUILD)/unit: AlpsProtocolTests.c $(HEADERS) | $(BUILD)
	$(CC) $(CFLAGS) $(SANITIZE) $< -o $@

$(BUILD)/core: AlpsCoreTests.c $(SRC_DIR)/AlpsCore.c $(HEADERS) | $(BUILD)
	$(CC) $(CFLAGS) $(SANITIZE) AlpsCoreTests.c $(SRC_DIR)/AlpsCore.c -o $@

fuzz: $(addprefix $(BUILD)/,$(FUZZERS))

$(BUILD)/fuzz_core: fuzz_core.c $(SRC_DIR)/AlpsCore.c $(HEADERS) | $(BUILD)
	$(CC) $(CFLAGS) $(SANITIZE) -fsanitize=fuzzer fuzz_core.c $(SRC_DIR)/AlpsCore.c -o $@

$(BUILD)/fuzz_%: fuzz_%.c $(HEADERS) | $(BUILD)
	$(CC) $(CFLAGS) $(SANITIZE) -fsanitize=fuzzer $< -o $@

run-fuzz: fuzz
	@for f in $(FUZZERS); do \
		mkdir -p corpus/$$f $(BUILD)/corpus/$$f; \
		echo "== $$f ($(FUZZ_SECONDS) s)"; \
		./$(BUILD)/$$f -max_total_time=$(FUZZ_SECONDS) -print_final_stats=1 $(BUILD)/corpus/$$f corpus/$$f || exit 1; \
	done

# The same core tests against the Rust core (AlpsCoreRust) instead of AlpsCore.c. The object is built with the
# test-exports feature, which also exports the protocol helpers for RustProtocolDiff.c.
test-rust: $(RBUILD)/core $(RBUILD)/protocol_diff $(RBUILD)/fuzz_core_replay
	./$(RBUILD)/core
	./$(RBUILD)/protocol_diff
	./$(RBUILD)/fuzz_core_replay

rust-object:
	FEATURES=test-exports $(RUST_DIR)/build-object.sh

$(RBUILD)/core: AlpsCoreTests.c $(SRC_DIR)/AlpsCoreLog.c rust-object $(HEADERS) | $(RBUILD)
	$(CC) $(CFLAGS) $(SANITIZE) AlpsCoreTests.c $(SRC_DIR)/AlpsCoreLog.c $(RUST_OBJ) -o $@

$(RBUILD)/protocol_diff: RustProtocolDiff.c $(SRC_DIR)/AlpsCoreLog.c rust-object $(HEADERS) | $(RBUILD)
	$(CC) $(CFLAGS) $(SANITIZE) RustProtocolDiff.c $(SRC_DIR)/AlpsCoreLog.c $(RUST_OBJ) -o $@

$(RBUILD)/fuzz_core_replay: fuzz_core.c fuzz_replay.c $(SRC_DIR)/AlpsCoreLog.c rust-object $(HEADERS) | $(RBUILD)
	$(CC) $(CFLAGS) $(SANITIZE) fuzz_core.c fuzz_replay.c $(SRC_DIR)/AlpsCoreLog.c $(RUST_OBJ) -o $@

$(RBUILD):
	mkdir -p $@

$(BUILD):
	mkdir -p $@

clean:
	rm -rf $(BUILD) $(RBUILD)
