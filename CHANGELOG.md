# Changelog

## 2.0.0-dev.10 (patch: package embed)

- **Fix:** embedded packages (`collections`, `logging`, …): `__init__.cpi` registered under the package name; submodule import tries embed before filesystem
- `import collections` / `collections.abc` / `asyncio` work without external `lib/`

## 2.0.0-dev.10

- `collections` package + `collections.abc`; `abc.ABCMeta` subclass tracking
- Builtins `dir`, `aiter`, `anext`; expanded exception hierarchy / errno mapping
- Fix: `return`/`break`/`continue` in `for`/`while` `else` (wrong block / use-after-free)
- `signal` and `select` modules; interruptible sleep/select/poll; `__index__` for native ints
- `codecs` registry, error handlers, incremental/stream APIs
- 176 tests pass / 5 xfail; 52 stdlib modules embedded

## 2.0.0-dev.9

- pathlib, os/posix, subprocess, shutil, glob, tempfile
- zlib / gzip / zipfile / tarfile (pure C DEFLATE)
- 152 tests; 30 modules embedded

## 2.0.0-dev.8

- hashlib / hmac (pure C, no OpenSSL)

## 2.0.0-dev.7

- struct / binascii / base64; int.to_bytes / from_bytes

## 2.0.0-dev.6

- Embedded stdlib pipeline (`tools/gen_stdlib.py` → `src/stdlib_data.c`)
- Regex engine (`_re` + `lib/re.cpi`)

## 2.0.0-dev

- Phase 0+ interpreter core (VM, compiler, modules)
