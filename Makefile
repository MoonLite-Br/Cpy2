CC      ?= cc
WARN    := -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Werror
CFLAGS  ?= -O2
CFLAGS  += -std=c11 -D_POSIX_C_SOURCE=200809L $(WARN)
SRC     := $(sort $(wildcard src/*.c))
BIN     := bin/cpy2
LDFLAGS += -lm

all: $(BIN)

src/stdlib_data.c: $(wildcard lib/*.cpi) $(wildcard lib/**/*.cpi) tools/gen_stdlib.py
	python3 tools/gen_stdlib.py

$(BIN): src/stdlib_data.c $(SRC) $(wildcard src/*.h)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(SRC) $(LDFLAGS)

# AddressSanitizer + UBSan build, used by CI on every commit
asan: CFLAGS := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
asan: BIN := bin/cpy2-asan
asan:
	@mkdir -p bin
	python3 tools/gen_stdlib.py
	$(CC) $(CFLAGS) -std=c11 -D_POSIX_C_SOURCE=200809L $(WARN) -o bin/cpy2-asan $(SRC) $(LDFLAGS)

# Stress build: a collection at every safe point, under ASan; finds objects the collector frees while still in use
gcstress: CFLAGS := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -DGC_STRESS
gcstress:
	@mkdir -p bin
	$(CC) $(CFLAGS) -std=c11 -D_POSIX_C_SOURCE=200809L $(WARN) -o bin/cpy2-gcstress $(SRC) $(LDFLAGS)

check-gcstress: gcstress
	@CPY2=$(CURDIR)/bin/cpy2-gcstress ASAN_OPTIONS=detect_leaks=1 sh tests/run.sh

check: all
	@sh tests/run.sh

check-asan: asan
	@CPY2=$(CURDIR)/bin/cpy2-asan ASAN_OPTIONS=detect_leaks=1 sh tests/run.sh

# Portability matrix on one machine: gcc and clang, signed and unsigned char
# (unsigned char is the default on ARM, so it emulates Android/Termux arm64)
check-portable:
	@mkdir -p bin
	@for cc in gcc clang; do for uc in "" -funsigned-char; do \
	  echo "== $$cc $$uc"; \
	  $$cc -O2 -std=c11 -D_POSIX_C_SOURCE=200809L $(WARN) $$uc -o bin/cpy2-port $(SRC) -lm || exit 1; \
	  CPY2=$(CURDIR)/bin/cpy2-port sh tests/run.sh >bin/port.log 2>&1 || { cat bin/port.log; exit 1; }; \
	  tail -1 bin/port.log; \
	done; done

lint:
	@sh tools/check_repo.sh

clean:
	rm -rf bin build

.PHONY: all asan gcstress check-gcstress check check-asan check-portable lint clean
