# Changelog

## 2.0.0-dev

### Breaking changes

- Generic aliases such as `list[int]`, `dict[str, int]`, `tuple[int, ...]`, `set[...]`, `frozenset[...]`,
  `type[...]`, and `collections.deque` / `defaultdict` / `OrderedDict` / `Counter` / `ChainMap[...]` evaluate to
  `types.GenericAlias` (`lib/_genericalias.cpi`) instead of the bare class. `isinstance(x, list[int])` raises
  `TypeError`, matching CPython 3.13.
- Real traceback objects replace the internal `vm->tb` array. Exception printing and `__del__` timing for locals of a
  raising frame follow CPython 3.13 (locals live until the `except` block ends). Raising and catching an exception that
  crosses a frame is about 2x slower.
- `dir()` without arguments lists the calling scope (bound locals, cells, free variables; class-body namespace) instead
  of always listing module globals.

### User-visible changes

- Mutating a container from inside `__eq__`, `__lt__`, `__hash__`, `__repr__` or a sort key no longer corrupts memory
  (`make fuzz`). Sorting a list that is modified during the sort raises `ValueError`.
- Closing, flushing or writing a file another thread is reading no longer freezes the process; `close` takes effect when
  the read returns. A daemon thread blocked on read no longer blocks exit.
- More paths raise `MemoryError` instead of aborting: precision, `expandtabs`, `replace`, `split`, in-place repeat,
  sorting, slicing, padding, big-integer arithmetic, `os.read`, `urandom`.
- Source nested deeper than 10000 levels is a `SyntaxError` instead of a segfault.
- Faster arithmetic on plain numbers (no subclass dispatch for non-objects).
- Unicode tables for `isalpha`, `isdigit`, `isdecimal`, `isnumeric`, `isidentifier`. `repr` escapes unprintable
  characters; `ascii` / `!a` / `%a` escape non-ASCII.
- New: `str.isprintable`, `str.istitle`, `str.format_map`, `ExceptionGroup` (without `except*`).
- Slotted subclasses of `list`, `str`, `dict` and related types only accept declared names. `__slots__` uses fixed
  storage, member descriptors, no instance `__dict__` unless allowed, layout-conflict checks, and optional
  `__weakref__`. `dataclass(slots=True)` / `weakref_slot=True` work. `obj.__dict__` can be assigned and deleted; a class
  `__dict__` is a read-only mapping proxy. Dataclass `__init__` assigns through `setattr` so property setters run.
- Threads: `threading` uses OS threads under a global interpreter lock; new `queue` module; `make check-tsan`.
- Deeply nested container compare/hash and deeply nested iterators raise `RecursionError`. Out-of-memory raises
  `MemoryError` (limits in SPEC.md section 6).
- `list += iterable` accepts any iterable; `zip(strict=True)`; `map()` takes any number of iterables.
- Unicode 15.0 case tables for case methods (`tools/gen_unicode_case.py`).
- Traceback no longer prints ahead of earlier `print` output. `make check-portable` stops on the first failure.
- SPEC.md: search path variable is `CPY2PATH`; `cpm` is planned.
- Subclassing `str` / `bytes` / `bytearray` and container dunder overrides. Tests: `tests/lang/t91_str_subclass.cpi`,
  `tests/lang/t91_str_subclass_more.cpi`, `tests/lang/t91_container_dunders.cpi`.
- `fractions.Fraction`, `numbers`, numeric hash, modular inverse `pow`, scope-aware `dir()`, match/case, GC,
  filesystem stack, `zlib` / `hashlib` / `re` / `struct` / `asyncio`, and related stdlib under `lib/`.
- Phase 0 baseline: SPEC draft, repo/CI scaffolding, tests ported from Cpy 1.14.

### Internal notes

- `make pgo` and `make gate` exist in the tree; release binaries are still plain `-O2` (no PGO in artifacts).
- Embedded stdlib: `tools/gen_stdlib.py` writes `src/stdlib_data.c` from all `lib/**/*.cpi`.
- Traceback implementation: `src/traceback.c`. Thread support: `src/thread.c`, link with `-pthread`.
- ASan fixed a use-after-free on the path string in `posix` error reporting.
- Android NDK: `strtok_r`; `getgrall` via `getgrgid` under `__ANDROID__`.
- CI: x86_64 on `ubuntu-22.04`; benches in CI; soft-fail for drift in `tests/lang/t58_logging.cpi`.
- Behaviour notes compare against CPython 3.13.
