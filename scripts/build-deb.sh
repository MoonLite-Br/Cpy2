#!/bin/sh
set -e
cd "$(dirname "$0")/.."
VER="${1:-2.0.0-dev.20}"
DEBVER=$(echo "$VER" | tr '_' '-')
make clean 2>/dev/null || true
CFLAGS="-O2 -flto" make pgo
test -x bin/cpy2
TMP="${TMPDIR:-/tmp}/cpy2-deb-$$"
rm -rf "$TMP"
mkdir -p "$TMP/DEBIAN" "$TMP/usr/bin" "$TMP/usr/share/doc/cpy2"
install -m 0755 bin/cpy2 "$TMP/usr/bin/cpy2"
cp LICENSE "$TMP/usr/share/doc/cpy2/copyright" 2>/dev/null || true
ARCH=$(dpkg --print-architecture 2>/dev/null || uname -m)
case "$ARCH" in x86_64) ARCH=amd64 ;; aarch64|arm64) ARCH=arm64 ;; esac
SIZE=$(du -sk "$TMP" | cut -f1)
cat > "$TMP/DEBIAN/control" <<CTL
Package: cpy2
Version: ${DEBVER}-1
Section: interpreters
Priority: optional
Architecture: $ARCH
Maintainer: moonlite-admin <moonlite-admin@users.noreply.github.com>
Depends: libc6
Installed-Size: $SIZE
Homepage: https://github.com/MoonLite-Br/Cpy2
Description: Cpy2 interpreter (embedded stdlib, PGO)
CTL
mkdir -p build
OUT="build/cpy2_${DEBVER}-1_${ARCH}.deb"
dpkg-deb --root-owner-group --build "$TMP" "/tmp/cpy2_${DEBVER}-1_${ARCH}.deb"
cp "/tmp/cpy2_${DEBVER}-1_${ARCH}.deb" "$OUT"
rm -rf "$TMP" "/tmp/cpy2_${DEBVER}-1_${ARCH}.deb"
ls -la "$OUT"
