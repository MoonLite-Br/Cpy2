# Cpy2

A small scripting language with Python-inspired syntax, written in C11. Source files end in `.cpi`.

> **Status: pre-alpha (2.0.0-dev.10).** Self-contained binary with **embedded** stdlib (52 modules including collections, asyncio, pathlib, zlib, re, …).
> Mature 1.x line: [Cpy](https://github.com/MoonLite-Br/Cpy).



## Build and test

```sh
make            # builds bin/cpy2
make check      # runs the test-suite
make check-asan # same, under AddressSanitizer + UBSan
make lint       # repository hygiene gate
make check-portable # gcc/clang x signed/unsigned char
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

`make` runs `tools/gen_stdlib.py` → `src/stdlib_data.c`. No external `lib/` at runtime.


## Install (prebuilt)

```sh
curl -LO https://github.com/MoonLite-Br/Cpy2/releases/download/v2.0.0-dev.10/cpy2-linux-x86_64.bin
chmod +x cpy2-linux-x86_64.bin
./cpy2-linux-x86_64.bin -v
./cpy2-linux-x86_64.bin script.cpi
```

Arm64 / Termux / `.deb` assets are on the same release page.

## CLI

```
cpy2 [-h] [-v|-V|--version] [--dump-ast FILE] [file.cpi]
```

- No `-c` / stdin execution (unknown flags are treated as **filenames** → `cannot read …`).
- Exit status: `0` success; non-zero on syntax/runtime errors (when not truncated by a pipe).

## Embedded standard library

`make` runs `tools/gen_stdlib.py`, packing `lib/**/*.cpi` into `src/stdlib_data.c`.
Package dirs (`collections/__init__.cpi`) are also registered as `collections`.
Runtime does not need a `lib/` directory next to the binary. `$CPY2PATH` still adds search paths.

## Known limits (fuzz / smoke)

| Topic | Behavior |
|-------|----------|
| Bad CLI flags (`-c`, `--foo`) | `cannot read <flag>` (treated as path) |
| Incomplete syntax | `SyntaxError` with caret |
| `import collections` / `asyncio` | Fixed in post-10 embed patch (packages) |
| Deep recursion | Stack overflow / abort after many frames |
| Huge ints (`2**10000`) | Supported (bigint) |
| UTF-8 BOM | Accepted |
| Embedded NUL in source | Parse may stop at first NUL |
| Random garbage | `SyntaxError` / invalid character; should not crash |

## Build

```sh
make          # embeds stdlib + builds bin/cpy2
make check    # language tests
make check-asan
```
