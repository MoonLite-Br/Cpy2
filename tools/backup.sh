#!/bin/sh
# Strict backup: a git bundle (full history) and a source tarball, written to every destination given.
# Usage: tools/backup.sh DEST_DIR [DEST_DIR ...]   (keeps the 5 newest of each kind per destination)
cd "$(dirname "$0")/.." || exit 1
[ $# -gt 0 ] || { echo "usage: tools/backup.sh DEST_DIR..." >&2; exit 2; }
git diff --quiet && git diff --cached --quiet || { echo "backup: uncommitted changes; commit first" >&2; exit 1; }
stamp=$(date -u +%Y%m%dT%H%M%SZ); head=$(git rev-parse --short HEAD)
for d in "$@"; do
  mkdir -p "$d" || exit 1
  git bundle create "$d/Cpy2-$stamp-$head.bundle" --all >/dev/null 2>&1 || exit 1
  git archive --format=tar.gz --prefix=Cpy2/ -o "$d/Cpy2-$stamp-$head.tar.gz" HEAD || exit 1
  git bundle verify "$d/Cpy2-$stamp-$head.bundle" >/dev/null 2>&1 || { echo "backup: bundle verify failed in $d" >&2; exit 1; }
  for kind in bundle tar.gz; do ls -1t "$d"/Cpy2-*."$kind" | tail -n +6 | while read -r old; do rm -f "$old"; done; done
  echo "backup: $d/Cpy2-$stamp-$head.{bundle,tar.gz}"
done
