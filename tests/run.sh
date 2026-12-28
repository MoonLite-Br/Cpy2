#!/bin/sh
# Test runner.  tests/lang/tNN_name.cpi is run from inside tests/lang and its stdout must equal tNN_name.out.
# tests/xfail.txt lists the tests that are expected to fail because the feature is not built yet.
#   - a test in the list that FAILS is fine (known backlog)
#   - a test in the list that PASSES is an error: delete it from the list (the backlog only shrinks)
#   - a test NOT in the list must pass
# Usage: sh tests/run.sh        (CPY2=path/to/binary to test another build)
cd "$(dirname "$0")" || exit 1
BIN=${CPY2:-../bin/cpy2}
[ -x "$BIN" ] || { echo "run.sh: $BIN not built (run make)"; exit 1; }
BIN=$(cd "$(dirname "$BIN")" && pwd)/$(basename "$BIN")
T=$(mktemp -d) || exit 1
trap 'rm -rf "$T"' EXIT

pass=0; fail=0; xfail=0; xpass=0

# --- command line ---
want="cpy2 $(sed -n 's/.*CPY2_VERSION "\(.*\)"/\1/p' ../src/version.h)"
for flag in -v -V --version; do
  if [ "$("$BIN" $flag)" = "$want" ]; then pass=$((pass+1)); else fail=$((fail+1)); echo "FAIL  cli: $flag"; fi
done
if "$BIN" -h >/dev/null 2>&1; then pass=$((pass+1)); else fail=$((fail+1)); echo "FAIL  cli: -h"; fi

# --- diagnostics and exit statuses ---
# expect_run NAME STATUS PATTERN CMD...: stderr must match the grep pattern and the exit status must equal STATUS.
expect_run() {
  name=$1; want_status=$2; pat=$3; shift 3
  "$@" >/dev/null 2>"$T/diag"; got=$?
  if [ "$got" = "$want_status" ] && { [ -z "$pat" ] || grep -q -- "$pat" "$T/diag"; }; then pass=$((pass+1))
  else fail=$((fail+1)); echo "FAIL  diag: $name (status $got, wanted $want_status)"; head -3 "$T/diag"; fi
}
mkdir "$T/adir"
printf 'print(1)\0print(2)\n' >"$T/nul.cpi"
printf 'x = [1,2,3\nprint(1)\n' >"$T/open.cpi"
printf 'x = 1 +\n' >"$T/syn.cpi"
printf 'def f(n): return f(n+1)\nf(0)\n' >"$T/rec.cpi"
printf '\001\002 = 1\n' >"$T/ctl.cpi"
printf 'print(%s)\n' "$(awk 'BEGIN{for(i=0;i<3000;i++)printf "a"}')" >"$T/longname.cpi"
: >"$T/empty.cpi"
expect_run "missing file" 2 "No such file" "$BIN" "$T/nope.cpi"
expect_run "directory" 2 "is a directory" "$BIN" "$T/adir"
expect_run "unknown option" 2 "unknown option '--nope'" "$BIN" --nope
expect_run "-c needs code" 2 "needs an argument" "$BIN" -c
expect_run "nul byte" 3 "null bytes" "$BIN" "$T/nul.cpi"
expect_run "unclosed bracket" 3 "'\[' was never closed" "$BIN" "$T/open.cpi"
expect_run "syntax status" 3 "invalid syntax: unexpected end of line" "$BIN" "$T/syn.cpi"
expect_run "-c syntax" 3 "SyntaxError" "$BIN" -c "x = "
expect_run "match unreachable name" 3 "name capture 'a' makes remaining patterns unreachable" "$BIN" -c "match 1:
    case a: pass
    case 2: pass"
expect_run "match unreachable wildcard" 3 "wildcard makes remaining patterns unreachable" "$BIN" -c "match 1:
    case _: pass
    case 2: pass"
expect_run "match duplicate name" 3 "multiple assignments to name 'a' in pattern" "$BIN" -c "match 1:
    case (a, a): pass"
expect_run "match or names" 3 "alternative patterns bind different names" "$BIN" -c "match 1:
    case 1 | a: pass"
expect_run "match two stars" 3 "multiple starred names in sequence pattern" "$BIN" -c "match 1:
    case [*a, *b]: pass"
expect_run "-c exit code" 7 "" "$BIN" -c "raise SystemExit(7)"
expect_run "uncaught" 1 "ValueError: boom" "$BIN" -c "raise ValueError('boom')"
expect_run "chained traceback cause" 1 "direct cause of the following exception" "$BIN" -c "def f():
    try:
        1/0
    except ZeroDivisionError as e:
        raise KeyError('k') from e
f()"
expect_run "chained traceback frames" 1 "line 5, in f" "$BIN" -c "def f():
    try:
        1/0
    except ZeroDivisionError as e:
        raise KeyError('k') from e
f()"
expect_run "bare raise keeps the original line" 1 "line 3, in f" "$BIN" -c "def f():
    try:
        1/0
    except ZeroDivisionError:
        raise
f()"
expect_run "interrupt" 130 "KeyboardInterrupt" "$BIN" -c "raise KeyboardInterrupt"
expect_run "empty file" 0 "" "$BIN" "$T/empty.cpi"
expect_run "repeated frames collapse" 1 "Previous line repeated 996 more times" "$BIN" "$T/rec.cpi"
if [ "$("$BIN" "$T/rec.cpi" 2>&1 | wc -c)" -lt 2000 ]; then pass=$((pass+1)); else fail=$((fail+1)); echo "FAIL  diag: recursion traceback is long"; fi
"$BIN" "$T/ctl.cpi" >/dev/null 2>"$T/diag"
if ! grep -q "$(printf '\001')" "$T/diag" && grep -q '\\x01' "$T/diag"; then pass=$((pass+1)); else fail=$((fail+1)); echo "FAIL  diag: control bytes are not escaped"; fi
if [ "$("$BIN" "$T/longname.cpi" 2>&1 | wc -c)" -lt 800 ]; then pass=$((pass+1)); else fail=$((fail+1)); echo "FAIL  diag: long identifier error is long"; fi
if [ "$("$BIN" -c 'import sys; print(sys.argv)' a b)" = "['-c', 'a', 'b']" ]; then pass=$((pass+1)); else fail=$((fail+1)); echo "FAIL  cli: -c argv"; fi

# --- out of memory ---
# A capped address space; skipped where the binary cannot even start under it (ASan builds).
if sh -c 'ulimit -v 300000 && "$0" -c "" && :' "$BIN" >/dev/null 2>&1; then
  capped() { (ulimit -v 300000 && "$BIN" -c "$1"); }
  expect_run "oom uncaught" 1 "MemoryError" capped 'x = []
while True: x.append("a" * 10**6)'
  for grow in 'x.append("a" * 10**6)' 'x.append([1, 2])' 'x.append("a" * 100)' 'x.append({len(x): 1})'; do
    expect_run "oom caught: $grow" 0 "" capped "x = []
try:
    while True: $grow
except MemoryError:
    del x"
  done
  expect_run 'oom size 0' 1 "MemoryError" capped '"%.*f" % (10**9, 1.5)'
  expect_run 'oom size 1' 1 "MemoryError" capped 'format(1.5, ".1000000000f")'
  expect_run 'oom size 2' 1 "MemoryError" capped '"\t".expandtabs(2000000000)'
  expect_run 'oom size 3' 1 "MemoryError" capped 'x = [1] * 10**6; x *= 10**6'
  expect_run 'oom size 4' 1 "MemoryError" capped 'b"a".center(10**10)'
  expect_run 'oom size 5' 1 "MemoryError" capped '(1).to_bytes(10**10, "big")'
  expect_run 'oom size 6' 1 "MemoryError" capped 's = "a" * 10**7; s.replace("a", s)'
  expect_run 'oom size 7' 1 "MemoryError" capped 'x = "a " * 20000000; x.split()'
  expect_run 'oom size 8' 1 "MemoryError" capped 'l = [1] * 8000000; t = tuple(l); u = sorted(l); v = l[::-1]'
  expect_run 'oom size 9' 1 "MemoryError" capped 's = "a" * 50000000; "%s%s%s%s" % (s, s, s, s)'
  for big in 'list(range(10**9))' '[0] * 10**9' '"a" * 10**12' 'bytearray(10**10)' '"x".ljust(10**10)' '{i: i for i in range(10**9)}'; do
    expect_run "oom single: $big" 1 "MemoryError" capped "$big"
  done
fi
expect_run "traceback after output" 1 "" sh -c '[ "$("$0" -c "print(1)
1/0" 2>&1 | head -1)" = 1 ] || exit 2; exit 1' "$BIN"

# --- https against a local openssl s_server ---
if sh https/run.sh "$BIN"; then pass=$((pass + 1)); else fail=$((fail + 1)); fi

# --- parser tests ---
# tests/parse/NAME.cpi must dump (cpy2 --dump-ast) to NAME.ast; tests/parse/errors/NAME.cpi must fail with the
# single line "LINE:COL: KIND: message" in NAME.err.  A few inputs that cannot be stored as clean text files
# (BOM, CRLF, invalid UTF-8) are generated here.
parse_ok() {
  if "$BIN" --dump-ast "$1" >"$T/ast" 2>"$T/err" && cmp -s "$2" "$T/ast"; then pass=$((pass+1))
  else fail=$((fail+1)); echo "FAIL  parse: $1"; diff "$2" "$T/ast" | head -5; head -3 "$T/err"; fi
}
parse_err() {
  if "$BIN" --dump-ast "$1" >/dev/null 2>"$T/err"; then fail=$((fail+1)); echo "FAIL  parse-error: $1 parsed without error"
  else
    sed 's/^[^:]*://' "$T/err" >"$T/err2"
    if cmp -s "$2" "$T/err2"; then pass=$((pass+1))
    else fail=$((fail+1)); echo "FAIL  parse-error: $1"; diff "$2" "$T/err2" | head -5; fi
  fi
}
for f in parse/*.cpi; do parse_ok "$f" "${f%.cpi}.ast"; done
for f in parse/errors/*.cpi; do parse_err "$f" "${f%.cpi}.err"; done
printf '\357\273\277x = 1\n' >"$T/bom.cpi"
printf '(assign@1 (targets (name x)) (int 1))\n' >"$T/bom.ast"
parse_ok "$T/bom.cpi" "$T/bom.ast"
printf 'if x:\r\n    y = 1\r\n    z = """a\r\nb"""\r\n' >"$T/crlf.cpi"
printf '(if@1 (name x)\n  (body\n    (assign@2 (targets (name y)) (int 1))\n    (assign@3 (targets (name z)) (str "a\\nb"))))\n' >"$T/crlf.ast"
parse_ok "$T/crlf.cpi" "$T/crlf.ast"
printf 'x = 1' >"$T/noeol.cpi"
printf '(assign@1 (targets (name x)) (int 1))\n' >"$T/noeol.ast"
parse_ok "$T/noeol.cpi" "$T/noeol.ast"
printf 'x = "a\377b"\n' >"$T/badutf.cpi"
printf '1:7: SyntaxError: invalid UTF-8 byte sequence\n' >"$T/badutf.err"
parse_err "$T/badutf.cpi" "$T/badutf.err"
printf '' >"$T/empty.cpi"
parse_ok "$T/empty.cpi" "$T/empty.cpi"

# --- language tests ---
cd lang || exit 1
for f in t*.cpi; do
  name=${f%.cpi}
  expect_fail=0; grep -qx "$name" ../xfail.txt && expect_fail=1
  if "$BIN" "$f" >"$T/out" 2>"$T/err" && cmp -s "${name}.out" "$T/out"; then ok=1; else ok=0; fi
  if [ $ok = 1 ] && [ $expect_fail = 0 ]; then pass=$((pass+1))
  elif [ $ok = 0 ] && [ $expect_fail = 1 ]; then xfail=$((xfail+1))
  elif [ $ok = 1 ]; then xpass=$((xpass+1)); echo "XPASS $name (passes now: remove it from tests/xfail.txt)"
  else fail=$((fail+1)); echo "FAIL  $name"; head -5 "$T/err"; fi
done

echo "passed: $pass  failed: $fail  expected-failures: $xfail  unexpected-passes: $xpass"
[ $fail = 0 ] && [ $xpass = 0 ]
