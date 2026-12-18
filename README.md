# Cpy2

A small scripting language with Python-inspired syntax, written in C11. Source files end in `.cpi`.

> **Status: pre-alpha (2.0.0-dev.7).** Self-contained binary: stdlib `.cpi` is **embedded** at build time.
> Mature 1.x: [Cpy](https://github.com/MoonLite-Br/Cpy).


## Embedded standard library

`make` runs `tools/gen_stdlib.py`, packing every `lib/**/*.cpi` into `src/stdlib_data.c`.
The binary imports stdlib without a `lib/` directory. `$CPY2PATH` still adds filesystem search paths.
