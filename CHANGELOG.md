# Changelog

## 2.0.0-dev

- Faster attribute lookup (a cache over the MRO), about 30% less memory for small dicts and instances, and `make pgo`
  now also uses LTO.
- TLS: one thread can send while another is in `recv`.
- Fixed: uncaught exception groups print their members; huge bounds in `find`, `index` and range slicing;
  `tuple.index` takes start and stop, `list.index` honours stop; `%5%` is an error; `bytes.hex(sep, bytes_per_sep)`.
- Ctrl+C raises `KeyboardInterrupt`, also in blocking calls; an uncaught one ends the process by SIGINT.
  `asyncio.run` cleans up its tasks after an error.
- New: `except*`, private name mangling, `bytes % args`, module `__annotations__`, `range` beyond 64 bits, notes in
  `traceback`.
- Format specifications are checked and padded like Python's; float `//` and `%` signs, `%d` of huge floats, `sum`,
  `split(None, 0)` and `pow(x, 0, 1)` fixed. All found by the new `tools/fuzz_diff.py`.
- `cpy2 -V` prints the release serial (2.0.0-dev.19).
- New: `sys.version_info`, `sys.hexversion`, `sys.implementation`. `from module import name` now asks a module's
  `__getattr__` when it is a built-in function too.
- Tests no longer assume `/tmp` or `/usr/bin/sh` (Termux). `make pgo` handles clang.
- HTTPS client: `ssl`, `http.client.HTTPSConnection` and `https` in `urllib.request`, through the system OpenSSL, with
  certificate and host name checks on by default.
- Fixed crashes when `__del__`, `__index__` or a generator changes the container being operated on.
- Methods reject surplus arguments. Exceptions always have `args`; `__getitem__` alone makes a class iterable; `:=` in
  a comprehension binds outside it; duplicate keywords through `**` are an error; `StopIteration` inside a generator
  becomes `RuntimeError`; changing a dict or set while iterating it raises; `asyncio.run` cancels sleeping tasks.
- Edge cases in slicing, `find`, operators, `OrderedDict`, `Counter`, formatting, `int`, `float` and `math.log`.
- New: `add_note`, `float.hex`, `bytes.istitle`, `bytes.expandtabs`, `open(fd)`, `os.fdopen`, `namedtuple(rename=)`.
- ROADMAP.md.
- Fixed memory errors when a container is changed from inside `__eq__`, `__lt__`, `__hash__`, `__repr__` or a sort key
  (`make fuzz` covers this). Sorting a list that gets modified raises `ValueError`.
- Closing, flushing or writing a file another thread is reading no longer freezes the program; `close` takes effect when
  the read returns. A daemon thread blocked reading no longer prevents exit.
- `make pgo`, `make gate`.
- More operations raise `MemoryError` instead of aborting: precision, `expandtabs`, `replace`, `split`, in-place repeat,
  sorting, slicing, padding, big-integer arithmetic, `os.read` and `urandom`.
- Source nested more than 10000 levels deep is a `SyntaxError` instead of a segfault.
- Faster arithmetic on plain numbers (no subclass dispatch for non-objects).
- Unicode tables for `isalpha`, `isdigit`, `isdecimal`, `isnumeric`, `isidentifier`; `repr` escapes unprintable
  characters and `ascii`/`!a`/`%a` escape everything outside ASCII.
- New: `str.isprintable`, `str.istitle`, `str.format_map`, `ExceptionGroup` (without `except*`).
- Slotted subclasses of `list`, `str`, `dict` and friends only accept the declared names.
- Comparing or hashing deeply nested containers, and pulling from deeply nested iterators, raises `RecursionError`
  instead of segfaulting.
- Running out of memory raises `MemoryError` instead of aborting (limits in SPEC.md section 6).
- `list += iterable` works for any iterable; `zip(strict=True)`; `map()` takes any number of iterables.
- `__slots__` has real fixed storage: member descriptors, no instance `__dict__`, layout-conflict and class-variable
  errors, `weakref` support only with `__weakref__`, and `dataclass(slots=True)` / `weakref_slot=True`.
- `obj.__dict__` can be assigned and deleted; a class `__dict__` is a read-only mapping proxy.
- A dataclass `__init__` assigns through `setattr`, so property setters run.
- `upper/lower/casefold/title/capitalize/swapcase/isupper/islower` use the full Unicode 15.0 case tables
  (`tools/gen_unicode_case.py`).
- A traceback no longer appears ahead of earlier `print` output; `make check-portable` stops on a failing test.
- Threads: `threading` runs OS threads under a global interpreter lock; new `queue` module; `make check-tsan`.
- SPEC.md: the search path variable is `CPY2PATH`; `cpm` is planned.
- `str`, `bytes` and `bytearray` can be subclassed: `class S(str)` instances keep their class, methods, `__dict__`,
  `__new__`/`__init__` overrides and the user's `__repr__/__str__/__hash__/__eq__/__add__/__iter__/...`; `str.__new__(cls, v)`,
  `__getnewargs__`, `str.__eq__/__hash__` on them work, `str(s)` returns a plain `str` unless `__str__` is overridden, and `copy`
  handles them. `class C(str, Enum)` members are real `str` objects and `StrEnum` derives from `str`.
- Instances of list/tuple/dict/set subclasses honour user `__add__`, `__radd__`, `__mul__`, `__iadd__`, unary operators
  and `__iter__` (`list(x)`) overrides, which used to be ignored. Tests t91_str_subclass, t91_str_subclass_more,
  t91_container_dunders.
- `fractions.Fraction` and `numbers` (Number, Complex, Real, Rational, Integral) as in CPython; `object.__subclasshook__`.
  Along the way: `hash()` of ints and floats is CPython's (modulo 2**61 - 1, so `hash(Fraction(1, 2)) == hash(0.5)` and equal
  numbers are equal dict keys); `int / int` is correctly rounded beyond 2**53 (it was rounded twice); `math` functions
  accept objects with `__float__` or `__index__`, and `math.floor/ceil/trunc` use `__floor__/__ceil__/__trunc__`;
  `random.randint` over the whole signed 64-bit range no longer loops forever and the module-level `randint` and
  `randrange` fall back to big ints like the `Random` methods. Tests t90_fractions, t90_numeric_hash.
- A user-defined `__getattribute__` is honoured (it used to be ignored): `__getattr__` still catches its
  AttributeError, `object.__getattribute__` is the default lookup, and the attribute-name TypeError reads like CPython's.
  Test t89_getattribute.
- `__import__(name, globals, locals, fromlist, level)` builtin. Test t90_import_builtin.
- Generic aliases: `list[int]`, `dict[str, int]`, `tuple[int, ...]`, `set[...]`, `frozenset[...]`, `type[...]` and
  `collections.deque/defaultdict/OrderedDict/Counter/ChainMap[...]` evaluate to a `types.GenericAlias`
  (`lib/_genericalias.cpi`, loaded on first use) with `__origin__`, `__args__`, `__parameters__`, CPython's repr,
  equality and hash, calling (sets `__orig_class__`), attribute forwarding, type-variable substitution, `|` unions and
  the TypeError of `isinstance(x, list[int])`. They used to be the bare class.
- `class X(list[int])`, `class B(A[int])` and any base with `__mro_entries__` work (`__build_class__` replaces such
  bases and records `__orig_bases__`); `int | str` is a `types.UnionType` that `isinstance`/`issubclass` accept
  (through `__instancecheck__`/`__subclasscheck__` on the object, also `typing.Union[...]` and `isinstance(x, List)`).
- Module-level `__getattr__` (PEP 562), also for `from m import name`; `types.ModuleType(name, doc=None)`.
- `repr` of a class includes its module and qualified name (`<class '__main__.Outer.Inner'>`, built-ins stay bare).
  Test t88_generic_alias.
- Real traceback objects (`src/traceback.c`): every frame an exception leaves, or is caught in, gets a `traceback`
  node pushed onto `exc.__traceback__` (`tb_frame`, `tb_lineno`, `tb_lasti`, `tb_next`), with a `frame` object holding
  `f_code`, `f_globals`, `f_builtins`, `f_locals` (a snapshot), `f_lineno`, `f_lasti` and `f_back`. Passing an
  exception on (bare `raise`, `finally`, `with`) adds no node; `raise exc` on a caught instance extends its chain, as in
  CPython. The printer walks the chain for every exception of a `__cause__`/`__context__` chain, and the old
  `vm->tb` array and its save/restore code are gone. `types.TracebackType/FrameType/CodeType`,
  `BaseException.with_traceback`, `traceback.walk_tb`, `code.co_*` and `function.__code__` exist; `traceback.extract_tb`
  and friends read the chain. Because the frames' variables now live as long as the traceback, `__del__` timing
  matches CPython (locals of a raising frame go away when the `except` block ends). Cost: an exception that passes
  through a frame is about 2x slower to raise and catch. Tests t88, t89 and three `tests/run.sh` diagnostics.
- Releasing objects past 100 nested levels is deferred until the outermost release returns (CPython's "trashcan"), so
  freeing a very long chain (a million nested lists, a traceback grown by raising one exception 300000 times) no
  longer overflows the C stack.
- `dir()` without arguments lists the names of the calling scope: the bound locals, cells and free variables inside a
  function, the namespace inside a class body (it listed the module's globals everywhere).
- `shutil.get_terminal_size()` returns `os.terminal_size` (repr `os.terminal_size(columns=80, lines=24)`, one class).
- Iterators over lists, tuples, strings, ranges, dicts, sets and bytes have `__length_hint__`, so
  `operator.length_hint(iter(...))` is exact.
- Syntax errors: two adjacent expressions inside brackets say "invalid syntax. Perhaps you forgot a comma?" as
  CPython does. Test t87 and tests/parse/errors/comma_hint_*.
- `__del__`: runs when the last reference goes away (also for instances of classes derived from `list`, `dict`, ...),
  once per object, with an object that may resurrect itself; the cycle collector runs the finalizers of garbage cycles
  (oldest first) before clearing them and looks again afterwards; at exit the `__main__` namespace is emptied and a
  last collection runs, so objects still alive get their `__del__`. An error in `__del__` is printed to stderr and
  ignored; the error being handled by the code that triggered the release is left alone. Lists and tuples release
  their items last to first, as CPython does. Test t86.
- `pow(base, -n, mod)` computes the modular inverse (ValueError "base is not invertible for the given modulus" when
  there is none); it works for any size of int. Test t84.
- `random.randrange` and `random.randint` accept ints beyond 64 bits (a Python fallback following CPython); the
  message for `randrange(0)` is CPython's "empty range for randrange()". Test t85.
- `memoryview` (one dimension) over `bytes` and `bytearray` (`lib/_memoryview.cpi`, a builtin loaded on first use):
  indexing and slicing (steps too) give views that share the memory, item and slice assignment, formats
  `B b c ? h H i I l L q Q f d` through `cast`, `tobytes/tolist/hex/release/toreadonly`, context manager, `nbytes`,
  `readonly`, `format`, `itemsize`, `shape`, `strides`, `obj`, hashing and comparison. Natives of `posix`, `_socket`,
  `_hashlib`, `_zlib` and the methods of `bytes`, `bytearray` and files read a memoryview argument as the bytes it
  holds (`Builtin.bytes_args`); `bytes(view)`, `b"".join`, `b"x" + view`, `str(view, enc)`, `struct`, `hashlib`,
  `hmac`, `zlib` and `BytesIO.write` accept it too. Natives that write into a buffer (`recv_into`) do not take views.
  Tests t81, t82.
- `slice.indices(length)` and slicing of a `range` (which gives a range). Test t83.
- `make check-gcstress` runs in about 90 s instead of more than 15 min: the stress build still collects at every
  safe point after an allocation while the heap is small, and on a big heap waits for 1/64 of it (a collection walks
  the whole heap, so the old rule made a run quadratic). Measured against the build before the dict views: the views
  cost about 3 %; the quadratic collector cost was the cause.
- Undefined behaviour found by UBSan and fixed: `memmove` on the empty list in slice assignment, left shift overflow
  check of small ints, `memcpy` of no names in an or-pattern without captures.
- Live dict views: `keys()`, `values()` and `items()` return `dict_keys`, `dict_values` and `dict_items` objects
  (`lib/_dictviews.cpi`, snapshots through the native `_dictparts`) that follow later changes of the dict. They have
  `len`, `in`, iteration, `reversed`, `repr`, `.mapping` (the dict itself, where CPython gives a read-only proxy), and
  keys/items also the set operators, comparisons and `isdisjoint`. Iterating a view does not raise when the dict
  changes size meanwhile. Test t80.
- Docs: SPEC.md section 10 lists the known limitations and the roadmap; the exit status of a syntax error is 3.
- `match` statement: `match`/`case` are soft keywords (a line is a match statement only when it ends with `:` and is
  followed by an indented `case`). Patterns: literals (signed numbers, complex, strings, bytes, `None`/`True`/`False`
  compared with `is`), captures and `_`, dotted value names, sequences with `*rest`, mappings with `**rest`, class
  patterns (positional through `__match_args__`, keywords), `|` alternatives, `as`, groups and guards. The compiler
  keeps the subject on the stack and emits plain bytecode; the runtime helpers are in `lib/_match.cpi`
  (`__match_seq__`, `__match_keys__`, `__match_cls__`, loaded lazily). Compile-time errors: unreachable cases after an
  irrefutable pattern, duplicate capture names, alternatives binding different names, several starred names. Known
  difference: a sequence subject is copied to a list before its items are matched, and a mapping key expression is
  evaluated once per case. Tests t79, `tests/parse/match.cpi`, `tests/parse/errors/match_*`.
- Cycle collector (Phase 3): `src/gc.c` does a full trial-deletion collection over every tracked container (lists,
  dicts, sets, tuples, instances, classes, functions, cells, bound methods, modules, iterators), started at safe points
  of the interpreter loop when net container allocations pass an adaptive threshold (`max(2000, live/2)`). Only
  references held by tracked containers are subtracted, so references from frames or C code keep objects alive and the
  collector can leak but not free something in use. The `gc` module: `collect`, `enable`, `disable`, `isenabled`,
  `get_count`, `get/set_threshold`, `get_stats`, `get_objects`, `is_tracked`, `get_referents`, `get_referrers`,
  `garbage`, `callbacks`. An object that is being freed is untracked before its weakref callbacks run. New
  `make check-gcstress` (ASan build that collects at every safe point) runs the whole suite. Known gap: cycles that
  pass through a suspended generator's frame are not collected. t99 is no longer an expected failure; tests t78.
- Performance: `s += t` and `s = s + t` append in place when the variable (local, global or module-level name) holds
  the only reference to `s`, with doubling capacity, so building a string in a loop is linear (the 300,000-iteration
  report went from ~400 s to 0.03 s; `bench/b_str.cpi` 0.16 s). Test t77.
- Android/bionic: `pwd.getpwall()` probes uids because bionic has no `getpwent()` (build fix).
- Networking: native `_socket` (BSD socket calls on file descriptors) with `lib/socket.cpi` (`socket` class with
  timeouts and non-blocking mode, `makefile`, `accept`, `create_connection`, `create_server`, `socketpair`,
  `getaddrinfo` and friends, address-family and socket-kind enums, `gaierror`); `http` (`HTTPStatus`, `HTTPMethod`),
  `http.client` (plain HTTP/1.1, chunked bodies), `urllib.parse`, `urllib.error`, `urllib.response`,
  `urllib.request` (`urlopen`, `Request`, redirects, `file:`). There is no TLS: `https` URLs raise `URLError`.
  `sys.executable`; `enum` functional API accepts a mapping; `namedtuple` repr uses the subclass name;
  the parser's internal `accept` was renamed (it shadowed libc `accept`). t13 is no longer an expected failure.
- Complex numbers: the `3j` literal and the `complex` type (`lib/_complex.cpi`, loaded on first use: arithmetic,
  CPython repr/hash/format, string parsing) and `cmath` (all functions, CPython's algorithms and branch cuts);
  `int.conjugate`/`float.conjugate`. t103 is no longer an expected failure.
- `pwd` and `grp` (native `_pwd`/`_grp` plus named-tuple wrappers): `getpwnam`, `getpwuid`, `getpwall`, `getgrnam`,
  `getgrgid`, `getgrall`, `struct_passwd`, `struct_group`.
- Diagnostics: tracebacks collapse runs of identical frames (`[Previous line repeated N more times]`, a
  RecursionError traceback went from ~59 KB to 350 bytes) and cut long source lines and messages; `NameError`
  shortens very long identifiers; syntax errors escape control and invalid bytes, show a window around the caret and
  count columns in characters; an unclosed bracket is reported at the bracket (`'[' was never closed`);
  "invalid syntax" now says what was found and, where known, what was expected.
- Command line: `cpy2 -c CODE`, `--` ends options, unknown options are an error, the message for an unreadable file
  gives the reason (missing, permission, is a directory), a directory is no longer run silently, a NUL byte in the
  source is a SyntaxError. Exit status: 0 ok, 1 uncaught exception, 2 command line or file error, 3 syntax error,
  130 KeyboardInterrupt; `SystemExit` keeps its own code.
- `re`: `RegexFlag` (an `IntFlag` with CPython's repr) and `Scanner`. `json` is now a package with `json.decoder`,
  `json.encoder`, `json.scanner` and `json.detect_encoding`.
- `random` is now native `_random` plus `lib/random.cpi`: independent `Random` instances (own state, subclassable,
  `getstate`/`setstate` in CPython's format), `SystemRandom`, `randbytes`, `triangular`, `normalvariate`,
  `lognormvariate`, `expovariate`, `vonmisesvariate`, `gammavariate`, `betavariate`, `paretovariate`,
  `weibullvariate`, `binomialvariate`; seeded int sequences match CPython.
- `math` is now `_math` (native) plus `lib/math.cpi` (`prod`, `sumprod`); added `acosh`, `asinh`, `atanh`, `cbrt`, `erf`,
  `erfc`, `exp2`, `expm1`, `log1p`, `gamma`/`lgamma` (CPython's Lanczos implementation), `remainder`, `fma`, `ulp`,
  `nextafter`, `fsum` (exact), `dist`.
- `functools`: `partialmethod`, `cached_property`, `singledispatch`, `singledispatchmethod`, `recursive_repr`,
  `partial` flattening and CPython's repr; `operator`: in-place functions, `matmul`, `call`, `indexOf`,
  `length_hint`; `itertools.batched`; `int`/`float` `real`/`imag`/`numerator`/`denominator`.
- Fixed `itertools.islice` reading one element past `stop`.
- `collections` is now a package: `collections.abc` (full ABC set with registration of the built-in types) plus
  `ChainMap`, `UserDict`, `UserList`, `UserString`. `abc.ABCMeta` tracks subclasses itself.
- Builtins `dir`, `aiter`, `anext`; the `Warning` family, `ConnectionError` family, `BlockingIOError`,
  `ChildProcessError`, `InterruptedError`, `ProcessLookupError`, `BufferError`, `FloatingPointError`, `SystemError`,
  `TabError`, `UnicodeTranslateError`; OS errors map `errno` to those subclasses. `dict(obj)` uses `keys()` and
  `__getitem__` of mapping-like objects.
- Fixed: `return`/`break`/`continue` in the `else` clause of a `for`/`while` was compiled inside the loop's own
  block (popping the iterator twice: use-after-free; `break` in an inner loop's `else` bound to the wrong loop).
- `signal` (`signal`, `getsignal`, `raise_signal`, `alarm`, `pause`, `setitimer`/`getitimer`, `siginterrupt`,
  `set_wakeup_fd`, `pthread_sigmask`, `sigpending`, `Signals`/`Handlers`/`Sigmasks` enums) and `select`
  (`select`, `poll`, `POLL*`). The C handler only records the signal; Python handlers run between instructions
  (calls, jumps, loop steps) and after an interrupted `time.sleep`/`select`/`poll`, which then resume. SIGINT keeps the
  operating system default until a handler is installed (`signal.default_int_handler` raises `KeyboardInterrupt`).
  Native functions taking integers now accept objects with `__index__` (e.g. `IntEnum` members).
- `codecs`: registry (`register`, `lookup`, `CodecInfo`), error handlers (`strict`, `ignore`, `replace`,
  `backslashreplace`, `xmlcharrefreplace`, `register_error`), incremental and stream codecs, `codecs.open`,
  `EncodedFile`, single-byte charmap codecs (cp437/850/866/1250-1254/1256, koi8-r/u, iso8859-2/5/7/9/15, mac-roman;
  tables generated by `tools/gen_charmaps.py`), `hex`/`base64`/`zlib`/`rot13`/`unicode_escape` codecs.
  `str.encode`, `bytes.decode`, `str(bytes, encoding)` and `open(..., encoding=, errors=)` use them for anything the
  built-in utf-8/16/32, ascii and latin-1 do not cover. Not supported: `surrogateescape`, `surrogatepass`,
  `namereplace`, and `+` modes with a non-UTF-8 encoding.
- `UnicodeEncodeError`/`UnicodeDecodeError` carry `encoding`, `object`, `start`, `end`, `reason` and CPython's messages
  (including `characters in position a-b` for runs).
- `weakref` (`ref`, `proxy`, `WeakMethod`, `WeakSet`, `WeakKeyDictionary`, `WeakValueDictionary`, `finalize`,
  `getweakrefcount`, `getweakrefs`) on a native registry: references clear and callbacks run the moment the target is
  released. Instances, functions, classes, modules and sets are referenceable; `ReferenceError` added. `finalize` does
  not run at exit (no `atexit` yet).
- `logging` (levels, `LogRecord`, `Formatter` with `%`/`{`/`$` styles, filters, `StreamHandler`, `FileHandler`,
  `NullHandler`, logger hierarchy, `LoggerAdapter`, `basicConfig`, `disable`, `shutdown`) and `logging.handlers`
  (`RotatingFileHandler`, `MemoryHandler`, `BufferingHandler`, `QueueHandler`); caller info (`funcName`, `lineno`)
  comes from the new `sys._callstack()`. Also `traceback`, a single-thread `threading` stand-in and `string.Formatter`.
- `textwrap` (`wrap`, `fill`, `shorten`, `dedent`, `indent`, `TextWrapper`) and `argparse` (positionals/optionals, `nargs`,
  all standard actions, groups, mutually exclusive groups, subparsers, parents, abbreviations, `fromfile_prefix_chars`,
  `parse_known_args`, `parse_intermixed_args`, help/usage formatting identical to CPython 3.13).
- `str.translate`, `str.maketrans`; `SystemExit.code`.
- `time`: native `_time` primitives (`localtime`, `gmtime`, `mktime`, `strftime`, timezone info) plus `lib/time.cpi` with
  `struct_time`, `asctime`, `ctime`, `strptime` (C locale), `timezone`/`altzone`/`daylight`/`tzname`/`tzset`.
- `datetime`: `date`, `time`, `datetime`, `timedelta`, `timezone`, `tzinfo`, ISO 8601 parsing/formatting, `strftime`/
  `strptime`, aware arithmetic, local-time conversion with DST `fold`. Output matches CPython in UTC, Asia/Ho_Chi_Minh,
  America/New_York, Europe/London and Australia/Lord_Howe.
- `float.as_integer_ratio`, `int.as_integer_ratio`, `math.frexp`, `math.ldexp`, `math.modf`.
- `typing`: `Any`, `Optional`, `Union`, `List`/`Dict`/`Set`/`Tuple`/... aliases, `Callable`, `Literal`, `ClassVar`, `Final`,
  `Annotated`, `TypeVar`, `Generic`, `Protocol` + `runtime_checkable`, `NamedTuple` (class and functional form),
  `TypedDict`, `NewType`, `cast`, `overload`, `get_origin`, `get_args`, `get_type_hints` (plain names only; there is no
  `eval`). Hints are not checked.
- `int | str` and `int | None` build union types; functions record `__annotations__` (parameters and `return`);
  builtin `globals()`; `import builtins`; native classes report `__module__ == 'builtins'` and `__qualname__`.
- `dataclasses`: `dataclass` (`init`, `repr`, `eq`, `order`, `unsafe_hash`, `frozen`, `kw_only`, `match_args`; `slots` is
  accepted and ignored), `field`, `fields`, `asdict`, `astuple`, `replace`, `make_dataclass`, `is_dataclass`, `InitVar`,
  `KW_ONLY`, `MISSING`, `FrozenInstanceError`, `__post_init__`; constructor errors use CPython's wording.
- Class bodies record annotations in `__annotations__`; `type(name, bases, ns)` sets `__qualname__`.
  (`list[int]`-style annotations are still the bare class.)
- `docs/bug_will_fix_later.md`: known error-reporting/CLI/parser issues scheduled for later.
- `enum`: `Enum`, `IntEnum`, `StrEnum`, `Flag`, `IntFlag`, `auto`, `unique`, aliases, functional API, `_missing_`,
  tuple values with `__init__`, member/class protocol (`len`, iteration, `in`, `[]`, `__members__`).
  Limits: no `str`/`int` mixin bases (`IntEnum`/`StrEnum` emulate them), `auto()` cannot be combined in the class body.
- Classes have `__qualname__`; `__index__` is honoured by list/tuple/str/bytes indexing and `%d`/`%x`; `==`/`<` etc.
  reach a user `__eq__`/`__lt__` when the other operand is a number or `None`; metaclass `__setattr__`/`__delattr__`.
- `abc` (`ABCMeta`, `ABC`, `abstractmethod`, `register`, CPython's instantiation errors), `contextlib` (`contextmanager`,
  `ContextDecorator`, `closing`, `suppress`, `redirect_stdout/stderr`, `nullcontext`, `chdir`, `ExitStack`), `copy`
  (`copy`, `deepcopy` with memo, `__copy__`/`__deepcopy__`/`__reduce__`-free object copying) and `types`
  (`FunctionType`, `ModuleType`, `SimpleNamespace`, `MappingProxyType`, `new_class`, ...).
- `print()` writes to the current `sys.stdout` (so `redirect_stdout` and user replacements work); instances of
  `list`/`dict`/... subclasses expose `__dict__`.
- Metaclasses: `class A(metaclass=M, key=value)`, metaclass `__new__`/`__init__`/`__call__`, dunders and properties
  on the metaclass (`__iter__`, `__len__`, `__getitem__`, `__contains__`, `__repr__`, ...), `__instancecheck__`/
  `__subclasscheck__`, `type.__call__`, `type.__prepare__`, `super()` inside metaclass methods, metaclass inheritance.
- `__init_subclass__` (with keyword arguments), `__set_name__`, user-defined descriptors (`__get__`/`__set__`/
  `__delete__`), `__class_getitem__`, `instance.__dict__`, `vars()`, `sys.exc_info()`.
  `list[int]`-style subscripts of builtin classes return the class itself (annotations only).
- Function attributes (`f.x = 1`, `f.__dict__`, writable `__name__`/`__qualname__`/`__doc__`/`__module__`), docstrings
  for modules, classes and functions (`__doc__`), and a real `functools.wraps`/`update_wrapper`.
- `json`: `loads`/`load`/`dumps`/`dump`, `JSONEncoder`/`JSONDecoder` with hooks, `indent`, `separators`, `sort_keys`,
  `ensure_ascii`, `allow_nan`, `skipkeys`, bytes input with encoding detection, `JSONDecodeError` with CPython's messages.
  Pure `.cpi` implementation (about 5 MB/s); a native accelerator is on the backlog.
- Codecs `utf-16`, `utf-16-le/be`, `utf-32`, `utf-32-le/be`, `utf-8-sig` for `str.encode`/`bytes.decode`.
- `int.__repr__`, `float.__repr__`, `str.__repr__`, `str.__str__` and friends are real methods; `SomeClass.__class__`.
- `gzip` (multi-member, text mode, CRC/length checks), `zipfile` (stored/deflated, read/write/append, `mkdir`,
  `open(..., 'w')`, extraction that drops `..` and absolute parts; no ZIP64, no encryption) and `tarfile` (ustar, GNU
  long names, PAX headers, hard/symbolic links, gzip, append mode, extraction filters `fully_trusted`/`tar`/`data`;
  default filter is `data`; no bzip2/xz). `shutil.make_archive`/`unpack_archive` for zip, tar, gztar.
- File objects gained `truncate`, `fileno`, `seekable`; `int()` and `float()` accept bytes.
- `subprocess` (`Popen`, `run`, `call`, `check_call`, `check_output`, `getoutput`, `getstatusoutput`, `communicate` with input and timeout, `PIPE`/`STDOUT`/`DEVNULL`, `CompletedProcess`, `CalledProcessError`, `TimeoutExpired`) over native `posix.spawn` (fork/exec with an error pipe, so exec failures raise `FileNotFoundError`/`PermissionError`), `posix.waitpid` and `posix.poll`. Not supported: `preexec_fn`, `pass_fds`, `user`/`group`/`umask`.
- `pathlib` (`PurePath`, `PurePosixPath`, `Path`, `PosixPath`): joins, parts, suffixes, `relative_to(walk_up=)`, `match`, `glob`/`rglob`, `walk`, read/write helpers, `touch`, `mkdir`, rename/replace, symlinks, `as_uri`. `open()` accepts any `os.PathLike`.
- Fix: use-after-free of the path in `posix` error reporting (found by ASan).
- Filesystem stack: native `posix` module (stat, scandir, symlinks, utimensat, fd I/O, pipes, statvfs, environment),
  and in `lib/`: `os` (stat_result, DirEntry/scandir, walk, makedirs, environ that writes through), `os.path`
  (`posixpath`), `stat`, `errno`, `io` (BytesIO, StringIO), `fnmatch`, `glob`, `tempfile`, `shutil`.
- Builtin types answer operator dunders (`(1).__add__`, `'a'.__len__`, `[].__contains__`, ...).
- `print(file=obj)` works with any object that has `write()`.
- `zlib`: dependency-free DEFLATE (`src/zdeflate.c`, structured after zlib's levels 1-9, strategies, window and memory
  levels) and inflate (`src/zinflate.c`) with zlib, raw, gzip and auto-detected framing; `compress`, `decompress`,
  `compressobj`, `decompressobj`, `crc32`, `adler32`. Limits: `compressobj` emits data at `flush()`, preset
  dictionaries (`zdict`) are not supported, level 0 uses 65535-byte stored blocks.
- `hashlib` (md5, sha1, sha2, sha3, shake, blake2b/s with key/salt/person, `pbkdf2_hmac`) and `hmac`, all in
  dependency-free C (`src/hashes.c`); `str.isascii`; `object.__new__`.
- `struct` (all formats, native/standard sizes and alignment, `Struct`, `pack_into`, `iter_unpack`), `binascii` and
  `base64` (b16/b32/b32hex/b64/a85/b85/z85) in `lib/`; native `_fp` for half/single/double packing.
- `int.to_bytes` / `int.from_bytes` (any size, signed or unsigned).
- `re` module: backtracking regex engine (`src/regex.c`), native binding `_re`, public API in `lib/re.cpi`.
  CPython-compatible syntax errors, groups, backreferences, lookaround, atomic groups, possessive and lazy
  repeats, conditionals, flags. Recursion depth is bounded by a 3 MB stack budget (`RecursionError`).
- `\d` and `str.isdigit` recognise Unicode decimal digits; `str.isidentifier`.
- async: `async for`, `async with`, async generators and comprehensions, `StopAsyncIteration`.
- async/await coroutines and `asyncio` (`lib/asyncio.cpi`); `__qualname__` in call-error messages.
- `frozenset`, set ordering operators, `dict |`, `dict.fromkeys`; stdlib in `lib/`: collections, itertools,
  functools, operator, heapq, bisect, string.
- Subclassing `list`, `tuple`, `dict` and `set`.
- Phase 0: specification draft, repository and CI scaffolding, test backlog migrated from Cpy 1.14.
