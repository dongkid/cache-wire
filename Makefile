CC      := gcc
CFLAGS  := -O3 -march=native -Wall -Wextra -std=gnu11
BIN_DIR := build

.PHONY: all test clean

all: $(BIN_DIR)/cc_wire $(BIN_DIR)/rs_codec

$(BIN_DIR):
	mkdir -p $(BIN_DIR)

$(BIN_DIR)/cc_wire: src/cc_wire.c | $(BIN_DIR)
	$(CC) $(CFLAGS) -o $@ $<

$(BIN_DIR)/rs_codec: src/rs_codec.c | $(BIN_DIR)
	$(CC) $(CFLAGS) -o $@ $<

test: all
	./$(BIN_DIR)/rs_codec selftest
	@set -e; \
	TMP_IN=$$(mktemp); TMP_OUT=$$(mktemp); \
	trap 'rm -f "$$TMP_IN" "$$TMP_OUT"' EXIT; \
	dd if=/dev/urandom of="$$TMP_IN" bs=1024 count=512 status=none; \
	python3 scripts/transfer.py "$$TMP_IN" "$$TMP_OUT" --send-cpu 0 --recv-cpu 1 --slot 58000

clean:
	rm -rf $(BIN_DIR)
