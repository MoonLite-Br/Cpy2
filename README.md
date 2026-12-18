# Cpy2

A small scripting language with Python-inspired syntax, written in C11. Source files end in `.cpi`.

> **Status: pre-alpha (2.0.0-dev.6).** Self-contained binary: stdlib `.cpi` is **embedded** at build time.
> Mature 1.x: [Cpy](https://github.com/MoonLite-Br/Cpy).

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
- `make check-portable` runs gcc and clang, with signed and unsigned `char` (ARM default), before you push.

Licence: MIT (see `LICENSE`).


## Embedded standard library

`make` runs `tools/gen_stdlib.py`, which packs every `lib/**/*.cpi` into `src/stdlib_data.c`.
The resulting `bin/cpy2` can `import re`, `collections`, … without a `lib/` directory next to the executable.
Override or extend paths with `$CPY2PATH` (filesystem modules still work and take precedence after embed lookup).
