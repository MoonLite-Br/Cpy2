CC      ?= cc
WARN    := -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Werror
CFLAGS  ?= -O2
CFLAGS  += -std=c11 -D_POSIX_C_SOURCE=200809L $(WARN)
SRC     := $(sort $(wildcard src/*.c))
BIN     := bin/cpy2
LDFLAGS += -lm

all: $(BIN)

$(BIN): $(SRC) $(wildcard src/*.h)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(SRC) $(LDFLAGS)

# AddressSanitizer + UBSan build, used by CI on every commit
asan: CFLAGS := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
asan: BIN := bin/cpy2-asan
asan:
	@mkdir -p bin
	$(CC) $(CFLAGS) -std=c11 -D_POSIX_C_SOURCE=200809L $(WARN) -Wno-format-truncation -o bin/cpy2-asan $(SRC) $(LDFLAGS)

check: all
	@sh tests/run.sh

check-asan: asan
	@CPY2=$(CURDIR)/bin/cpy2-asan ASAN_OPTIONS=detect_leaks=1 sh tests/run.sh

lint:
	@sh tools/check_repo.sh

clean:
	rm -rf bin build

.PHONY: all asan check check-asan lint clean
