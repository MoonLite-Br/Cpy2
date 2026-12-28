#!/bin/sh
# Repository hygiene gate (run by `make lint` and CI).  Fails on anything that should not be in the tree.
cd "$(dirname "$0")/.." || exit 1
bad=0
fail() { echo "lint: $*"; bad=1; }

# 1. only known top-level entries: new top-level files/dirs need a deliberate edit here.
allowed=".github .gitattributes .gitignore CHANGELOG.md LICENSE Makefile README.md ROADMAP.md SPEC.md bench docs lib scripts src tests tools"
for e in $(git ls-files | cut -d/ -f1 | sort -u); do
  case " $allowed " in *" $e "*) ;; *) fail "unexpected top-level entry: $e" ;; esac
done

# 2. no build products, bytecode, editor/work files tracked
git ls-files | grep -E '\.(o|a|so|pyc|orig|rej|bak|swp|tmp)$|(^|/)(__pycache__|\.DS_Store)(/|$)|(^|/)(COLLAB|NOTES|TODO|SCRATCH)[^/]*$' \
  | while read -r f; do echo "lint: junk file tracked: $f"; done | grep . && bad=1

# 3. every language test has its expected output (and vice versa)
for f in tests/lang/t*.cpi; do [ -f "${f%.cpi}.out" ] || fail "missing expected output for $f"; done
for f in tests/lang/t*.out; do [ -f "${f%.out}.cpi" ] || fail "orphan expected output $f"; done

# 4. every name in the xfail list exists (no stale entries)
while read -r n; do [ -f "tests/lang/$n.cpi" ] || fail "tests/xfail.txt names a missing test: $n"; done < tests/xfail.txt

# 5. no unfinished-work markers without an issue number, no trailing whitespace, LF line endings, final newline
if git grep -nE 'TODO|FIXME|XXX|HACK' -- 'src/*' 'lib/*' 'tools/*' 'Makefile' ':!tools/check_repo.sh' | grep -vE '(TODO|FIXME)\(#[0-9]+\)'; then fail "unfinished-work marker without an issue reference, e.g. TODO(#12)"; fi
if git grep -nIE '[[:space:]]+$' -- . ':!tests/lang/*.out' ':!*.md'; then fail "trailing whitespace"; fi
if git grep -lI $'\r' -- . ; then fail "CRLF line ending"; fi
for f in $(git ls-files 'src/*' 'lib/*' 'tools/*' 'Makefile' '*.md'); do [ -z "$(tail -c1 "$f")" ] || fail "no final newline: $f"; done

[ $bad = 0 ] && echo "lint: clean"
exit $bad
