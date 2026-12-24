# Changelog

## 2.0.0-dev

Pre-release, API chưa ổn định.

### Breaking changes

- Generic aliases: `list[int]`, `dict[str, int]`, `tuple[int, ...]`, `set[...]`, `frozenset[...]`, `type[...]`, and
  `collections.deque` / `defaultdict` / `OrderedDict` / `Counter` / `ChainMap[...]` now evaluate to a
  `types.GenericAlias` (see `lib/_genericalias.cpi`) instead of the bare class. `isinstance(x, list[int])` raises
  `TypeError` as in CPython 3.13.
- Real traceback objects replace the old internal `vm->tb` array. Exception printing and
  `__del__` timing for locals of a raising frame now follow CPython 3.13 (locals live until the `except` block ends).
  Raising and catching an exception that passes through a frame is about 2× slower.
- `dir()` without arguments lists the calling scope (bound locals, cells, free variables; class-body namespace) instead
  of always listing the module globals.

### User-visible changes

- Generic aliases and unions: `class X(list[int])`, `class B(A[int])`, bases with `__mro_entries__` (via
  `__build_class__`, records `__orig_bases__`); `int | str` is a `types.UnionType` accepted by
  `isinstance` / `issubclass` (also `typing.Union[...]`). Covered by `tests/lang/t88_generic_alias.cpi`.
- Module-level `__getattr__` (PEP 562), including `from m import name`; `types.ModuleType(name, doc=None)`.
- Class `repr` includes module and qualified name (`<class '__main__.Outer.Inner'>`; built-ins stay bare).
- Traceback / frame / code objects: `exc.__traceback__` chain (`tb_frame`, `tb_lineno`, `tb_lasti`, `tb_next`);
  `frame` with `f_code`, `f_globals`, `f_builtins`, `f_locals` (snapshot), `f_lineno`, `f_lasti`, `f_back`;
  `types.TracebackType` / `FrameType` / `CodeType`; `BaseException.with_traceback`; `traceback.walk_tb`,
  `traceback.extract_tb` and friends; `code.co_*`, `function.__code__`. Bare `raise` / `finally` / `with` do not add
  a node; `raise exc` on a caught instance extends the chain, matching CPython 3.13.
  Tests: `tests/lang/t88_traceback_objects.cpi`, `tests/lang/t89_traceback_flow.cpi`.
- Trashcan: releasing objects past 100 nested levels is deferred until the outermost release returns (as in
  CPython 3.13), so freeing a very long chain no longer overflows the C stack.
- `dir()` without arguments — see Breaking changes. `shutil.get_terminal_size()` returns `os.terminal_size`
  (repr `os.terminal_size(columns=80, lines=24)`). Iterators over lists, tuples, strings, ranges, dicts, sets and
  bytes implement `__length_hint__` so `operator.length_hint(iter(...))` is exact.
  Test: `tests/lang/t87_dir_hint_termsize.cpi`.
- Syntax errors for two adjacent expressions inside brackets: "invalid syntax. Perhaps you forgot a comma?"
  (CPython 3.13 wording). Tests: `tests/lang/t87_dir_hint_termsize.cpi` and `tests/parse/errors/comma_hint_*`.
- `__del__`: runs when the last reference goes away (including subclasses of `list`, `dict`, …), once per object,
  with possible resurrection; cycle collector runs finalizers of garbage cycles (oldest first) then scans again;
  at exit `__main__` is cleared and a last collection runs. Errors in `__del__` print to stderr and are ignored.
  Lists and tuples release items last-to-first as in CPython 3.13. Test: `tests/lang/t86_del.cpi`.
- `pow(base, -n, mod)` computes the modular inverse (`ValueError` "base is not invertible for the given modulus"
  when none exists); works for any size of int. Test: `tests/lang/t84_pow_inverse.cpi`.
- `match` / `case` (soft keywords): literals, captures, `_`, dotted names, sequences with `*rest`, mappings with
  `**rest`, class patterns, `|`, `as`, guards. Runtime helpers in `lib/_match.cpi`. Test: `tests/lang/t79_match.cpi`.
- Cycle GC (`src/gc.c`, `gc` module: `collect`, `enable` / `disable`, thresholds, `get_objects`, referents / referrers).
  Test: `tests/lang/t99_gc.cpi`, `tests/lang/t78_gc_more.cpi`. String append in place when the name holds the only
  reference. Test: `tests/lang/t77_str_append.cpi`.
- Filesystem stack: native `posix`; `os`, `os.path`, `stat`, `errno`, `io`, `fnmatch`, `glob`, `tempfile`, `shutil`,
  `pathlib.Path` (and `PurePath`), archives. Tests: `tests/lang/t95_os_fs.cpi`, `tests/lang/t96_subprocess_shutil.cpi`,
  `tests/lang/t97_pathlib.cpi`, `tests/lang/t98_archives.cpi`.
- `zlib` (DEFLATE/inflate, gzip/zlib/raw), `hashlib` / `hmac`, `struct`, `binascii`, `base64`, `re` (backtracking
  engine with lookaround, possessive / lazy repeats, conditionals). Tests: `tests/lang/t93_hash_zlib.cpi`,
  `tests/lang/t94_struct_b64.cpi`, `tests/lang/t91_re.cpi`, `tests/lang/t92_re_basic.cpi`.
- `int.to_bytes` / `int.from_bytes`; `frozenset`; set ordering; `dict |`, `dict.fromkeys`; subclassing `list` /
  `tuple` / `dict` / `set`; builtin types answer operator dunders; `print(file=obj)` with any `write()`.
- Async: `async for` / `async with`, async generators and comprehensions, `StopAsyncIteration`, `asyncio`
  (`lib/asyncio.cpi`).
- Stdlib in `lib/`: `collections`, `itertools`, `functools`, `operator`, `heapq`, `bisect`, `string`, `logging`,
  `json`, `http`, `urllib`, …
- Phase 0 baseline: SPEC draft, repository / CI scaffolding, tests migrated from Cpy 1.14.

### Internal notes

- Embedded stdlib via `tools/gen_stdlib.py` → `src/stdlib_data.c` (binary embeds all `lib/**/*.cpi`; package
  `__init__` aliases).
- Traceback implementation lives in `src/traceback.c`; the previous `vm->tb` save/restore path is removed.
- ASan found and fixed a use-after-free of the path string in `posix` error reporting.
- `make check-gcstress` (ASan build collecting at every safe point) exercises the full suite under aggressive GC.
- Android NDK: `strtok_r` instead of `strtok`; `getgrall` enumerates via `getgrgid` under `__ANDROID__`.
- CI: x86_64 builds on `ubuntu-22.04` for broader glibc compatibility; benches run in CI; soft-fail on known
  expectation drift (`tests/lang/t58_logging.cpi`).
- Comparisons and behavioural notes above are against **CPython 3.13**.
