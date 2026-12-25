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

- Deeply nested container compare/hash and deeply nested iterator pulls raise `RecursionError` instead of segfaulting.
  Out-of-memory raises `MemoryError` instead of aborting (limits in SPEC.md section 6).
- `list += iterable` accepts any iterable; `zip(strict=True)`; `map()` takes any number of iterables.
- `__slots__` rejects undeclared attributes and conflicting class variables.
- `upper` / `lower` / `casefold` / `title` / `capitalize` / `swapcase` / `isupper` / `islower` use Unicode 15.0 case
  tables (`tools/gen_unicode_case.py`).
- Traceback output no longer appears ahead of earlier `print` output. `make check-portable` stops on the first failing
  test. SPEC.md notes that threads are not implemented, the search path variable is `CPY2PATH`, and `cpm` is planned.
- Subclassing `str`, `bytes`, and `bytearray`: instances keep their class, methods, `__dict__`, `__new__`/`__init__`
  overrides, and user dunders. `str.__new__(cls, v)`, `__getnewargs__`, and `copy` handle them. `class C(str, Enum)`
  members are real `str` objects; `StrEnum` derives from `str`. Tests: `tests/lang/t91_str_subclass.cpi`,
  `tests/lang/t91_str_subclass_more.cpi`.
- List / tuple / dict / set subclass instances honour user `__add__`, `__radd__`, `__mul__`, `__iadd__`, unary
  operators and `__iter__` overrides. Test: `tests/lang/t91_container_dunders.cpi`.
- `fractions.Fraction` and `numbers` (`Number`, `Complex`, `Real`, `Rational`, `Integral`) as in CPython 3.13;
  `object.__subclasshook__`. Int/float `hash()` uses the CPython 3.13 scheme (modulo 2**61 - 1). `int / int` rounds
  correctly beyond 2**53. `math` accepts `__float__` / `__index__`; floor/ceil/trunc use the matching dunders.
  `random.randint` over the full signed 64-bit range no longer loops forever. Tests: `tests/lang/t90_fractions.cpi`,
  `tests/lang/t90_numeric_hash.cpi`.
- User-defined `__getattribute__` is called. Test: `tests/lang/t89_getattribute.cpi`.
- Builtin `__import__(name, globals, locals, fromlist, level)`. Test: `tests/lang/t90_import_builtin.cpi`.
- Generic aliases, unions, module-level `__getattr__` (PEP 562), qualified class `repr`. Test:
  `tests/lang/t88_generic_alias.cpi`.
- Traceback / frame / code objects (`src/traceback.c`). Tests: `tests/lang/t88_traceback_objects.cpi`,
  `tests/lang/t89_traceback_flow.cpi`.
- Trashcan for releases deeper than 100 nested levels (CPython 3.13).
- Scope-aware `dir()`; `shutil.get_terminal_size()` returns `os.terminal_size`; `__length_hint__` on common iterators.
  Test: `tests/lang/t87_dir_hint_termsize.cpi`.
- Bracket syntax errors use the CPython 3.13 comma hint message. See `tests/parse/errors/comma_hint_*`.
- `__del__` on last reference drop, cycle finalizers, exit-time collection. Test: `tests/lang/t86_del.cpi`.
- Modular inverse via `pow(base, -n, mod)`. Test: `tests/lang/t84_pow_inverse.cpi`.
- `match` / `case` soft keywords. Test: `tests/lang/t79_match.cpi`.
- Cycle GC (`src/gc.c`) and in-place string append. Tests: `tests/lang/t99_gc.cpi`, `tests/lang/t78_gc_more.cpi`,
  `tests/lang/t77_str_append.cpi`.
- Filesystem stack (`posix`, `os`, `pathlib`, archives, …). Tests: `tests/lang/t95_os_fs.cpi`,
  `tests/lang/t96_subprocess_shutil.cpi`, `tests/lang/t97_pathlib.cpi`, `tests/lang/t98_archives.cpi`.
- `zlib`, `hashlib` / `hmac`, `struct`, `binascii`, `base64`, `re`. Tests: `tests/lang/t93_hash_zlib.cpi`,
  `tests/lang/t94_struct_b64.cpi`, `tests/lang/t91_re.cpi`, `tests/lang/t92_re_basic.cpi`.
- `int.to_bytes` / `from_bytes`; `frozenset`; set ordering; `dict |`; container subclassing; operator dunders on
  builtins; `print(file=obj)`.
- Async: `async for` / `async with`, async generators, `StopAsyncIteration`, `asyncio`.
- Stdlib under `lib/`: `collections`, `itertools`, `functools`, `operator`, `heapq`, `bisect`, `string`, `logging`,
  `json`, `http`, `urllib`, and related packages.
- Phase 0 baseline: SPEC draft, repo/CI scaffolding, tests ported from Cpy 1.14.

### Internal notes

- Embedded stdlib: `tools/gen_stdlib.py` writes `src/stdlib_data.c` from all `lib/**/*.cpi`, with package `__init__`
  aliases.
- Traceback code is in `src/traceback.c`. The old `vm->tb` path is removed.
- ASan reported a use-after-free of the path string in `posix` error reporting; that path was fixed.
- `make check-gcstress` builds with ASan and collects at every safe point.
- Android NDK: `strtok_r` instead of `strtok`; `getgrall` walks gids with `getgrgid` under `__ANDROID__`.
- CI builds x86_64 on `ubuntu-22.04`. Benches run in CI. Soft-fail remains for expectation drift in
  `tests/lang/t58_logging.cpi`.
- Behaviour notes above compare against CPython 3.13.
