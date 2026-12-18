# Changelog

## 2.0.0-dev.6

- **Embedded stdlib:** `lib/*.cpi` compiled into the binary via `tools/gen_stdlib.py` → `src/stdlib_data.c` (no external `lib/` needed at runtime)
- Regex module (`_re` + `lib/re.cpi`); 135 tests passed / 12 xfail
- NDK-safe `strtok_r`; `OPARG_MAX`

## 2.0.0-dev.5

- Bytes/bigint, descriptors, stdlib modules; packaging CI

## 2.0.0-dev

- Phase 0 scaffolding
