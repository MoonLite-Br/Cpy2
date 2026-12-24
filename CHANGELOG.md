# Changelog

## 2.0.0-dev

Pre-release, API chưa ổn định.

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

- `fractions.Fraction` and `numbers` (`Number`, `Complex`, `Real`, `Rational`, `Integral`) as in CPython 3.13;
  `object.__subclasshook__`. `hash()` of ints and floats uses the CPython 3.13 scheme (modulo 2**61 - 1), so
  `hash(Fraction(1, 2)) == hash(0.5)` and equal numbers share dict keys. `int / int` rounds correctly beyond 2**53.
  `math` accepts objects with `__float__` or `__index__`; `math.floor` / `ceil` / `trunc` use the matching dunders.
  `random.randint` over the full signed 64-bit range no longer loops forever; module-level `randint` / `randrange` fall
  back to big ints like the `Random` methods. Tests: `tests/lang/t90_fractions.cpi`, `tests/lang/t90_numeric_hash.cpi`.
- User-defined `__getattribute__` is called (it was previously ignored). `__getattr__` still catches its
  `AttributeError`. `object.__getattribute__` remains the default lookup. Attribute-name `TypeError` wording matches
  CPython 3.13. Test: `tests/lang/t89_getattribute.cpi`.
- Builtin `__import__(name, globals, locals, fromlist, level)`. Test: `tests/lang/t90_import_builtin.cpi`.
- Generic aliases and unions: `class X(list[int])`, bases with `__mro_entries__` via `__build_class__` (records
  `__orig_bases__`); `int | str` is `types.UnionType` accepted by `isinstance` / `issubclass`. Module-level
  `__getattr__` (PEP 562) including `from m import name`; `types.ModuleType(name, doc=None)`. Class `repr` includes
  module and qualified name. Test: `tests/lang/t88_generic_alias.cpi`.
- Traceback / frame / code objects: `exc.__traceback__` chain; `frame` with `f_code`, `f_globals`, `f_builtins`,
  `f_locals` (snapshot), `f_lineno`, `f_lasti`, `f_back`; `types.TracebackType` / `FrameType` / `CodeType`;
  `BaseException.with_traceback`; `traceback.walk_tb`, `traceback.extract_tb`. Bare `raise` / `finally` / `with` do not
  add a node; `raise exc` on a caught instance extends the chain (CPython 3.13). Tests:
  `tests/lang/t88_traceback_objects.cpi`, `tests/lang/t89_traceback_flow.cpi`.
- Trashcan: releases deeper than 100 nested levels are deferred until the outermost release returns (CPython 3.13).
- `dir()` without arguments and `shutil.get_terminal_size()` returning `os.terminal_size`. Iterators over lists,
  tuples, strings, ranges, dicts, sets and bytes implement `__length_hint__`. Test:
  `tests/lang/t87_dir_hint_termsize.cpi`.
- Syntax errors for two adjacent expressions inside brackets use the CPython 3.13 message
  "invalid syntax. Perhaps you forgot a comma?". See `tests/parse/errors/comma_hint_*`.
- `__del__` runs on last reference drop (including subclasses of `list` / `dict`), once per object, with possible
  resurrection. Cycle collector runs finalizers of garbage cycles then scans again. At exit `__main__` is cleared and a
  last collection runs. Errors in `__del__` print to stderr and are ignored. Lists and tuples release items last to
  first. Test: `tests/lang/t86_del.cpi`.
- `pow(base, -n, mod)` returns the modular inverse, or `ValueError` when none exists. Test:
  `tests/lang/t84_pow_inverse.cpi`.
- `match` / `case` soft keywords with literals, captures, `_`, sequences, mappings, class patterns, `|`, guards.
  Helpers in `lib/_match.cpi`. Test: `tests/lang/t79_match.cpi`.
- Cycle GC (`src/gc.c`) and the `gc` module. Tests: `tests/lang/t99_gc.cpi`, `tests/lang/t78_gc_more.cpi`. In-place
  string append when the name holds the only reference. Test: `tests/lang/t77_str_append.cpi`.
- Filesystem: native `posix`; `os`, `os.path`, `stat`, `errno`, `io`, `fnmatch`, `glob`, `tempfile`, `shutil`,
  `pathlib`, archives. Tests: `tests/lang/t95_os_fs.cpi`, `tests/lang/t96_subprocess_shutil.cpi`,
  `tests/lang/t97_pathlib.cpi`, `tests/lang/t98_archives.cpi`.
- `zlib`, `hashlib` / `hmac`, `struct`, `binascii`, `base64`, `re`. Tests: `tests/lang/t93_hash_zlib.cpi`,
  `tests/lang/t94_struct_b64.cpi`, `tests/lang/t91_re.cpi`, `tests/lang/t92_re_basic.cpi`.
- `int.to_bytes` / `int.from_bytes`; `frozenset`; set ordering; `dict |`; subclassing `list` / `tuple` / `dict` /
  `set`; operator dunders on builtins; `print(file=obj)` with any `write()`.
- Async: `async for` / `async with`, async generators and comprehensions, `StopAsyncIteration`, `asyncio`
  (`lib/asyncio.cpi`).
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
- CI builds x86_64 on `ubuntu-22.04`. Benches run in CI. Soft-fail remains for the expectation drift in
  `tests/lang/t58_logging.cpi`.
- Behaviour notes above compare against CPython 3.13.
