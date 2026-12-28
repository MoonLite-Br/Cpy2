# Cpy2 language and runtime specification

Status: **Draft 0** (phase 0). Once approved this file is the single source of truth: code and tests follow it, not the
other way round. A change to behaviour starts as a change to this file. Words in capitals (MUST, SHOULD, MAY) are used as in RFC 2119.

## 1. Scope

Cpy2 is a scripting language with Python-inspired syntax, implemented as one small C11 program. Source files use the
extension `.cpi`. Cpy2 does **not** promise to run CPython code, and it does not load `.py` files. It supersedes the
1.x series (`1.14.x` stays a bugfix-only line).

Goals, in priority order: (1) correct and predictable, (2) small and portable (Linux, Android/Termux), (3) fast enough
for scripts and tools, (4) a pleasant standard library and package manager.

## 2. Source text

- Encoding: UTF-8. A byte-order mark MUST be ignored. Invalid UTF-8 is a `SyntaxError`.
- Lines end with LF or CRLF; both are accepted. Indentation is spaces; a tab in indentation is a `SyntaxError`.
- Identifiers follow Unicode `XID_Start`/`XID_Continue`. Keywords are reserved.
- Errors report file, line, column, the source line and a caret. Diagnostics are coloured only when stderr is a terminal
  and `NO_COLOR` is unset.

## 3. Data model

| Type | Notes |
| --- | --- |
| `NoneType`, `bool` | `bool` is a subtype of `int` |
| `int` | arbitrary precision; small values stay unboxed |
| `float` | IEEE-754 double; `repr` is the shortest string that round-trips |
| `complex` | pair of doubles |
| `str` | immutable UTF-8; indexing and slicing are by code point |
| `bytes`, `bytearray` | real types, never a text encoding in disguise |
| `list`, `tuple`, `dict`, `set`, `frozenset` | `dict` keeps insertion order; `dict` views are live |
| `function`, `method`, `class`, `module` | first-class objects |
| `generator`, `coroutine` | created by `yield` / `async def` |

Equality, hashing and ordering follow one consistent rule: objects that compare equal MUST have equal hashes;
`NaN != NaN`; `1 == 1.0 == True` and they hash alike.

## 4. Execution model

1. Source is parsed to an AST, compiled to bytecode, and executed by **one** virtual machine. There is no second engine.
2. Each call has a frame allocated on the heap. The VM MUST NOT recurse on the C stack for Cpy2-to-Cpy2 calls, so call
   depth is limited by the recursion limit (default 1000, settable) and memory, never by the C stack.
3. Exceptions are handled by the VM with per-code handler tables. `setjmp`/`longjmp` are not used.
4. Generators and coroutines are frames that can be suspended and resumed; they need no separate stack.
5. Memory: reference counting plus a cycle collector that is part of the object model from the first commit. Finalizers run
   at most once.
6. Threads are OS threads under one global interpreter lock: one thread runs Cpy2 code at a time, a waiter gets the lock
   within about 5 ms, and blocking calls (sleep, lock waits, sockets, pipes, `input`, child processes) release it.
   Signal handlers run in the main thread. The program ends when every non-daemon thread has. `asyncio` runs on the VM.

## 5. Modules and packages

- `import name` searches, in order: the importing script's directory, `cpi_modules/`, `CPY2PATH`, the standard library.
- Only `.cpi` files and packages (directories with `__init__.cpi`) are modules. If a `.py` file would have matched, the
  `ModuleNotFoundError` message names it and suggests renaming.
- Planned, not written yet: packages are managed by `cpm` with a `cpi.json` manifest, a lock file (`cpi.lock`) and sha256-verified downloads.

## 6. Errors

- Exceptions form the usual hierarchy rooted at `BaseException`. Uncaught exceptions print a traceback with source lines
  and exit with status 1; a `SyntaxError` in the main program exits 3; usage errors of the `cpy2` command exit 2.
- Tracebacks are real objects: `exc.__traceback__` is a chain of `traceback` nodes (`tb_frame`, `tb_lineno`, `tb_lasti`,
  `tb_next`, outermost frame first) whose `frame` objects carry `f_code`, `f_globals`, `f_builtins`, `f_locals`, `f_lineno`,
  `f_lasti` and `f_back`; `types.TracebackType`, `types.FrameType`, `BaseException.with_traceback` and the `traceback`
  module work on them. A frame object is a snapshot taken when the exception leaves (or is caught in) that frame:
  `f_locals` is a copy of the variables at that moment and `f_lineno` does not advance afterwards.
- Running out of memory raises `MemoryError`; exceeding the recursion limit raises `RecursionError`. Neither may crash the process.
  Allocations whose size the program chooses fail cleanly. When memory runs out little by little, spare blocks (32 MiB)
  give the handler room; a single internal allocation larger than the spares that has no size check can still abort, and
  an operating system that overcommits (Linux, Android by default) may kill the process without reporting a failure.
- A crash (SIGSEGV, abort) is always a bug in the runtime.

## 7. Standard library policy

- Written in `.cpi` wherever speed allows; native code only for the operating system, hashing, compression, sockets/TLS and `ffi`.
- Optional native dependencies (OpenSSL, zlib) MUST NOT change behaviour: with or without them, the tests give the same output
  except for features that need them (`https`, `zlib`). Hashes md5, sha1 and sha2, HMAC and PBKDF2 are built in.
- Every module has tests in `tests/lang` and a documented public surface; private names start with `_`.

## 8. Compatibility and versioning

- Semantic versioning. Before 2.0.0 stable, minor versions MAY break the language; each break is listed in `CHANGELOG.md`.
- From 2.0.0, a program that runs on `2.x` keeps running on later `2.y`.
- `cpm migrate` converts a 1.x project (manifest and layout) and reports every known behavioural difference.

## 9. Quality gates

Every commit MUST: build without warnings (`-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Werror`); pass `make check` and
`make check-asan`; pass `make lint` (repository hygiene); keep `tests/xfail.txt` honest (it may only shrink).

## 10. Known limitations and roadmap

Language and runtime, as of 2.0.0-dev. Items marked (2.0) are planned for the 2.0.0 release; the rest are open.

- Dict views follow the dict but iterating one never raises `RuntimeError` for a size change; `.mapping` is the dict.
- No `eval`/`exec`; `memoryview` has one dimension and covers `bytes` and `bytearray` only; no lone surrogates or
  `surrogateescape`.
- `__del__` follows CPython except that only the `__main__` namespace is emptied at exit.
- Built-in `int` and `float` cannot be subclassed, so `IntEnum`/`IntFlag` members are not `int` instances. (`str`, `bytes`
  and `bytearray` can: such objects carry a `Sub` block in front of the object, as the list/tuple/dict/set subclasses do.)
- Big integers use schoolbook multiplication.
- `__slots__` follows Python: fixed storage, member descriptors, no `__dict__` unless a base or the list provides one.
  Slotted subclasses of the built-in value and container types only accept the declared names.
- A `range` with a bound beyond 64 bits is implemented in Cpy2 code (slower; `type(r)` is not the built-in `range`).
- Source nested more than 10000 levels deep (a very long `a+b+...` or `elif` chain) is rejected.
- `asyncio` and `contextvars` state is shared by all threads: use one event loop, in one thread. Regular files are read and
  written holding the lock, and so is a `write` to a full pipe through a file object. No `_thread`-level `interrupt_main`,
  `threading.settrace` or `setprofile`.
- One import lock for all modules: a module that, while being imported, waits for a thread that imports deadlocks.
- C recursion over user data (comparison, hashing, nested iterators) stops with `RecursionError` at 2500 levels.
- There is no `os.fork`. TLS is client-side only and needs the system OpenSSL at run time; without it `import ssl`
  fails and `https` URLs raise `URLError`. What is left is listed in ROADMAP.md.
- The cycle collector does not reach cycles that pass through a suspended generator frame.
- The parser stops at the first syntax error (multi-error recovery needs the parser refactor of phase 7).
- `match`: a sequence subject is copied to a list before its items are matched, and mapping-key expressions are
  evaluated once per case.
- Not yet written: `ffi`, `sqlite3` (both listed in `tests/xfail.txt`).

## Appendix A. Decisions

| Decision | Choice | Reason |
| --- | --- | --- |
| Implementation language | C11, no required third-party library | builds with `clang` on Termux, one small binary |
| Execution | one bytecode VM, heap frames | no duplicated semantics; no C recursion; simple generators |
| Value representation | tagged 16-byte value | simple and debuggable; revisit with benchmarks in phase 6 |
| Memory | refcount + built-in cycle collector | keeps deterministic destruction and the FFI model |
| Exceptions | VM handler tables | no `setjmp`, no `-Wclobbered` |
| `str` / `bytes` | UTF-8 `str` with code-point index, real `bytes` | no latin-1 bridge at the native boundary |
| Concurrency | OS threads with a GIL; `asyncio` on the same VM | correctness first |
| Platforms | Linux x86_64 and arm64, Android/Termux arm64 required; macOS best effort; Windows after 2.0 | matches CI and the author's devices |
