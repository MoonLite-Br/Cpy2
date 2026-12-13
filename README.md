# Cpy2

A small scripting language with Python-inspired syntax, written in C11. Source files end in `.cpi`.

> **Status: pre-alpha (phase 0).** The repository holds the specification, the test backlog and the build/CI
> scaffolding. The interpreter core arrives in phase 1. For a working interpreter use
> [Cpy 1.x](https://github.com/MoonLite-Br/Cpy).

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
