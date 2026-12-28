# Cpy2 roadmap

SPEC.md says what Cpy2 is. This file says what is left, in which order, and when a step counts as done.
Phase numbers are the ones the repository already uses (0 specification, 3 garbage collector, 6 performance,
7 parser). Other work is listed as milestones so that no new numbers have to be invented.

## How work moves

- Branches: `fix/<topic>` for bugs, `feat/<milestone>` for new work. `main` always passes the gate.
  Fixes merge first; feature branches rebase on top.
- While coding: `make check`. Before merging: `make gate` (lint, tests, ASan, GC stress, TSan, fuzzers).
- Crashes and memory errors are fixed at once. Other bugs are batched at the end of the current milestone.
- A fixed bug leaves a test that failed before the fix. A *kind* of bug also gets a sweep in `tools/`.

**Done** means: the items are implemented, compared with CPython where it has the same feature, listed in
CHANGELOG.md, `make gate` passes, and it was tried on Termux.

## Done in 2.0.0-dev

- [x] Deep recursion and out-of-memory raise exceptions
- [x] Threads under a global interpreter lock, `queue`
- [x] `__slots__`, full Unicode case and character tables
- [x] HTTPS client (`ssl`, `http.client.HTTPSConnection`, `urllib.request`)

## M1: correctness debts

Done: `range` beyond 64 bits, private name mangling, `bytes % args`, module `__annotations__`, notes in `traceback`,
`except*`, Ctrl+C raising `KeyboardInterrupt`, differential fuzzing (`tools/fuzz_diff.py`).

Open, and it needs the target machine:

- [ ] Build and run the gate with clang and on Termux/Android

## M2: the rest of TLS

- [ ] Server side (`wrap_socket(server_side=True)`, `load_cert_chain`)
- [ ] Client certificates, `cadata`, `getpeercert`, `cipher`, ALPN
- [ ] HTTPS through a proxy (`CONNECT`)
- [ ] Check the system certificate store on Termux

## M3: language and library gaps

- [ ] `asyncio.TaskGroup`, `asyncio.timeout`
- [ ] `inspect`, `csv`, `shlex`, `statistics`, `uuid`, `array`, `concurrent.futures`, `decimal`
- [ ] `sys.getsizeof`, `io.TextIOWrapper`
- [ ] `os.fork` (needs a rule for forking with threads)

## Phase 6: performance

- [ ] Benchmarks recorded per release, on the target device
- [ ] Attribute and method lookup cache, then call fast path. Termux aarch64, dev.18: `b_oop` 0.97 s (CPython 0.58 s),
      `b_fib` 1.05 s (CPython 0.89 s); the other five are level or faster
- [ ] Peak memory of large lists. Termux, dev.18: `b_list` 36 MB (CPython 29 MB), `b_str` 36 MB (CPython 33 MB); a
      list element takes 16 bytes here and 8 in CPython
- [ ] Incremental build (object files) so the edit and test loop is shorter
- [ ] Revisit the 16-byte value representation
- [ ] Karatsuba multiplication for big integers

Done when the recorded benchmarks improve and none regresses by more than 5%.

## Phase 7: parser

- [ ] Replace `setjmp` error handling
- [ ] Report several syntax errors per run (docs/bug_will_fix_later.md)

## Decisions taken

- **Ctrl+C** follows Python: `KeyboardInterrupt`, so `finally` and `with` run.
- **Threads and files.** `close()` on a file another thread is reading returns at once and takes effect when the read
  ends; CPython waits.
