# userland/piano-top/Makefile — builds out/userland/piano-top without polluting userland/.
CC     ?= clang
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -I../../package/core/Common -I../../package/core/Contracts
OUT    := ../../out/userland
BIN    := $(OUT)/piano-top

.PHONY: all test clean

all: $(BIN)

$(BIN): piano-top.c ../../package/core/Common/types.h ../../package/core/Contracts/PowerTelemetryContract.h
	@mkdir -p "$(OUT)"
	$(CC) $(CFLAGS) piano-top.c -o "$(BIN)"

test:
	bash tests/run-host-tests.sh

clean:
	rm -f "$(BIN)"
