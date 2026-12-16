# Cpy2

A small scripting language with Python-inspired syntax, written in C11. Source files end in `.cpi`.

> **Status: pre-alpha (2.0.0-dev).** Lexer/parser/VM and core modules are in-tree; `make check` reports ~115 passes.
> Still evolving — for the mature 1.x line use [Cpy](https://github.com/MoonLite-Br/Cpy).

## Build and test

```sh
make            # builds bin/cpy2
make check      # runs the test-suite
make check-asan # same, under AddressSanitizer + UBSan
make lint       # repository hygiene gate
```

Needs only a C11 compiler and `make` (works with `clang` on Termux).

## Layout

| Path | Contents |
| --- | --- |
| `SPEC.md` | language and runtime specification (source of truth) |
| `src/` | the C implementation |
| `lib/` | standard library written in `.cpi` |
| `tests/lang/` | language tests: `tNN_name.cpi` with expected output `tNN_name.out` |
| `tests/xfail.txt` | tests that must fail until their feature lands; the list only shrinks |
| `bench/` | benchmarks |
| `tools/` | repository tooling |

## Contributing rules

- Behaviour changes start in `SPEC.md`; every change comes with a test.
- No work notes, scratch files, generated files or build products in the tree; `make lint` enforces it.
- No `TODO` without an issue number, e.g. `TODO(#12)`.
- CI must be green: Linux x86_64/arm64, sanitizers, Android NDK build.

Licence: MIT (see `LICENSE`).


## Prebuilt binaries

Tagged releases attach:

| Asset | Platform |
|-------|----------|
| `cpy2-linux-x86_64.bin` | Linux x86_64 (dynamic) |
| `cpy2-linux-arm64.bin` | Linux aarch64 (dynamic) |
| `cpy2-termux-arm64.bin` | Android/Termux aarch64 (NDK) |
| `cpy2_*-1_amd64.deb` / `arm64.deb` | Debian/Ubuntu |

```sh
make && sudo make install   # if install target exists
# or
./bin/cpy2 -v
```
