[![cpy-logo-on-dark-2264w.png](https://i.postimg.cc/gjy7DsNj/cpy-logo-on-dark-2264w.png)](https://postimg.cc/XBJxNfM6)

# Cpy2
Cpy2 is an interpreter, written in C11, for a scripting language with Python-like syntax. Source files use the
`.cpi` extension. It does not load `.py` files and does not promise to run code written for CPython.

## Status

This is a pre-release (2.0.0-dev). The language may still change between versions. There are known bugs that can
crash the interpreter, so do not use it to run untrusted code or for anything you depend on.

**Latest release:** [v2.0.0-dev.19](https://github.com/MoonLite-Br/Cpy2/releases/tag/v2.0.0-dev.19)
(linux x86_64/arm64, Termux arm64, and `.deb` packages).

## Building

You need a C11 compiler and `make`. Nothing else is needed to build. `https` uses the system's OpenSSL library if it
is there at run time (Termux: `pkg install openssl`). On Termux, use `clang` (same `make` flow as desktop). Prebuilt
Termux arm64 binaries are on the [Releases](https://github.com/MoonLite-Br/Cpy2/releases) page if you do not want to
compile on device.

```sh
make          # builds bin/cpy2
make check    # runs the tests
```

`make pgo` produces a faster build. It runs the programs in `bench/` to collect a profile and then recompiles with
it. With clang it also needs `llvm-profdata`.

The interpreter looks for its standard library in `../lib`, relative to the binary. If you move `bin/cpy2`, move
`lib/` with it or add the library directory to `CPY2PATH`. Release binaries embed the standard library, so a
standalone `cpy2-*.bin` does not need a separate `lib/` next to it.

## Running a program

Save this as `hello.cpi`:

```python
import threading
from dataclasses import dataclass


@dataclass
class Point:
    x: int
    y: int


def squares(n):
    for i in range(n):
        yield i * i


print(Point(2, 3))
print(list(squares(5)))

worker = threading.Thread(target=print, args=("hello from a thread",))
worker.start()
worker.join()
```

```console
$ bin/cpy2 hello.cpi
Point(x=2, y=3)
[0, 1, 4, 9, 16]
hello from a thread
```

To run a single line, use `-c`:

```console
$ bin/cpy2 -c 'print(2**100)'
1267650600228229401496703205376
```

`bin/cpy2 -h` lists the other options and the exit codes.

## Differences from Python

Some that you are likely to run into:

- There is no `eval` or `exec`.
- `asyncio.TaskGroup` and `os.fork` are missing.
- `int` and `float` cannot be subclassed.
- TLS is client side only: there are no TLS servers and no client certificates.
- Threads run one at a time under a global lock, and there is one import lock for all modules.
- Parts of the standard library are not written yet, including `csv`, `decimal`, `statistics`, `sqlite3` and
  `concurrent.futures`.

This list is not complete. Section 10 of [SPEC.md](SPEC.md) describes more limitations, and
[ROADMAP.md](ROADMAP.md) says what comes next.

## Source layout

| Path | Contents |
| --- | --- |
| `SPEC.md` | language and runtime specification |
| `ROADMAP.md` | what is left to do, and what counts as done |
| `src/` | interpreter and native modules, in C |
| `lib/` | standard library, in `.cpi` |
| `tests/lang/` | language tests; each `.cpi` file has a matching `.out` file |
| `tests/xfail.txt` | tests that are expected to fail for now |
| `bench/` | benchmark programs |
| `tools/` | repository scripts |

## Contributing

`SPEC.md` defines how the language should behave. To change behaviour, edit the spec first, and include a test with
every change. When a test listed in `tests/xfail.txt` starts passing, remove it from the list.

Before you push, run:

```sh
make gate             # lint, tests, sanitizers, thread checks and fuzzing (needs python3)
make check-portable   # needs gcc and clang
```

Do not commit build output or scratch files. A `TODO` needs an issue number, as in `TODO(#12)`.

## License

MIT. See [LICENSE](LICENSE).
