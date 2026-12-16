#!/bin/sh
# Build a .deb for cpy2 (Debian/Ubuntu). From repo root:
#   ./scripts/build-deb.sh [version]
set -e
cd "$(dirname "$0")/.."
VER="${1:-2.0.0-dev.3}"
# dpkg version cannot have underscores in weird ways; replace
DEBVER=$(echo "$VER" | tr '_' '-')
TMP="${TMPDIR:-/tmp}/cpy2-deb-$$"

make clean 2>/dev/null || true
make
test -x bin/cpy2

rm -rf "$TMP"
mkdir -p "$TMP/DEBIAN" "$TMP/usr/bin" "$TMP/usr/share/doc/cpy2"

install -m 0755 bin/cpy2 "$TMP/usr/bin/cpy2"
cp LICENSE "$TMP/usr/share/doc/cpy2/copyright" 2>/dev/null || true
printf 'cpy2 (%s-1) unstable; urgency=medium\n\n  * Package upstream %s\n\n -- moonlite-admin <moonlite-admin@users.noreply.github.com>  %s\n' \
  "$DEBVER" "$VER" "$(date -R)" > "$TMP/usr/share/doc/cpy2/changelog.Debian"
gzip -9nf "$TMP/usr/share/doc/cpy2/changelog.Debian"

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
Depends: libc6, libm6 | libc6
Installed-Size: $SIZE
Homepage: https://github.com/MoonLite-Br/Cpy2
Description: Python-inspired scripting language in C11 (cpy2)
 cpy2 runs .cpi programs. Pre-alpha 2.0 development line.
CTL

mkdir -p build
OUT="build/cpy2_${DEBVER}-1_${ARCH}.deb"
dpkg-deb --root-owner-group --build "$TMP" "/tmp/cpy2_${DEBVER}-1_${ARCH}.deb"
cp "/tmp/cpy2_${DEBVER}-1_${ARCH}.deb" "$OUT"
rm -rf "$TMP" "/tmp/cpy2_${DEBVER}-1_${ARCH}.deb"
ls -la "$OUT"
echo "Install: sudo dpkg -i $OUT"
