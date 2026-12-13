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
