CC      ?= cc
WARN    := -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Werror
CFLAGS  ?= -O2
CFLAGS  += -pthread -std=c11 -D_POSIX_C_SOURCE=200809L $(WARN)
SRC     := $(sort $(wildcard src/*.c))
BIN     := bin/cpy2
LDFLAGS += -lm -ldl

all: $(BIN)

src/stdlib_data.c: $(wildcard lib/*.cpi) $(wildcard lib/**/*.cpi) tools/gen_stdlib.py
	python3 tools/gen_stdlib.py

$(BIN): src/stdlib_data.c $(SRC) $(wildcard src/*.h)
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $(sort $(SRC) src/stdlib_data.c) $(LDFLAGS)

# AddressSanitizer + UBSan build, used by CI on every commit
asan: CFLAGS := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
asan: BIN := bin/cpy2-asan
asan:
	@mkdir -p bin
	@$(MAKE) -s src/stdlib_data.c
	$(CC) $(CFLAGS) -pthread -std=c11 -D_POSIX_C_SOURCE=200809L $(WARN) -o bin/cpy2-asan $(sort $(SRC) src/stdlib_data.c) $(LDFLAGS)

# Stress build: a collection at every safe point, under ASan; finds objects the collector frees while still in use
gcstress: CFLAGS := -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -DGC_STRESS
gcstress:
	@mkdir -p bin
	$(CC) $(CFLAGS) -pthread -std=c11 -D_POSIX_C_SOURCE=200809L $(WARN) -o bin/cpy2-gcstress $(SRC) $(LDFLAGS)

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
	  $$cc -O2 -pthread -std=c11 -D_POSIX_C_SOURCE=200809L $(WARN) $$uc -o bin/cpy2-port $(SRC) -lm || exit 1; \
	  CPY2=$(CURDIR)/bin/cpy2-port sh tests/run.sh >bin/port.log 2>&1 || { cat bin/port.log; exit 1; }; \
	  tail -1 bin/port.log; \
	done; done

lint:
	@sh tools/check_repo.sh

clean:
	rm -rf bin build

.PHONY: all asan gcstress check-gcstress check check-asan check-portable lint clean

# Data races between threads; only the threading tests exercise them.
check-tsan:
	@mkdir -p bin
	$(CC) -O1 -g -fsanitize=thread -pthread -std=c11 -D_POSIX_C_SOURCE=200809L $(WARN) -o bin/cpy2-tsan $(SRC) $(LDFLAGS)
	@cd tests/lang && for t in t*_thread*.cpi; do \
	  TSAN_OPTIONS=halt_on_error=1 ../../bin/cpy2-tsan $$t >/dev/null || { echo "FAIL $$t"; exit 1; }; echo "ok   $$t"; done

# Profile-guided, link-time optimised build: the one to release. Trained on bench/ (so benchmark figures from it
# flatter it a little). gcc and clang; clang also needs llvm-profdata (Termux: pkg install llvm). If the toolchain
# cannot do LTO: make pgo LTO=
LTO ?= -flto
pgo: src/stdlib_data.c
	@mkdir -p bin
	@rm -rf bin/prof
	$(CC) $(CFLAGS) $(LTO) -fprofile-generate=$(CURDIR)/bin/prof -o $(BIN) $(sort $(SRC) src/stdlib_data.c) $(LDFLAGS)
	@for b in bench/*.cpi; do $(BIN) $$b >/dev/null || exit 1; done
	@if $(CC) --version | grep -q clang; then llvm-profdata merge -o bin/prof/default.profdata bin/prof/*.profraw; fi
	$(CC) $(CFLAGS) $(LTO) -fprofile-use=$(CURDIR)/bin/prof -o $(BIN) $(sort $(SRC) src/stdlib_data.c) $(LDFLAGS)

# Containers changed from inside their elements' dunder methods, under ASan
fuzz: asan
	@python3 tools/fuzz_mutation.py $(CURDIR)/bin/cpy2-asan
	@python3 tools/fuzz_args.py $(CURDIR)/bin/cpy2-asan
	@python3 tools/fuzz_diff.py $(CURDIR)/bin/cpy2-asan 1

# Everything that has to pass before a merge
gate:
	@$(MAKE) -s lint && $(MAKE) -s check && $(MAKE) -s check-asan && $(MAKE) -s check-gcstress && \
	  $(MAKE) -s check-tsan && $(MAKE) -s fuzz && echo "gate: all passed"

.PHONY: pgo fuzz gate
