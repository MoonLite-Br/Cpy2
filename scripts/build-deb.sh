#!/bin/sh
set -e
cd "$(dirname "$0")/.."
VER="${1:-2.0.0-dev.19}"
DEBVER=$(echo "$VER" | tr '_' '-')
TMP="${TMPDIR:-/tmp}/cpy2-deb-$$"
make clean 2>/dev/null || true
make
test -x bin/cpy2
rm -rf "$TMP"
mkdir -p "$TMP/DEBIAN" "$TMP/usr/bin" "$TMP/usr/share/doc/cpy2" "$TMP/usr/lib/cpy2"
install -m 0755 bin/cpy2 "$TMP/usr/bin/cpy2"
# ship stdlib next to a fixed path; wrapper sets CPY2PATH
cp -a lib "$TMP/usr/lib/cpy2/"
# small wrapper so imports work without CPY2PATH
cat > "$TMP/usr/bin/cpy2" << 'WRAP'
#!/bin/sh
export CPY2PATH="${CPY2PATH:+$CPY2PATH:}/usr/lib/cpy2/lib"
exec /usr/lib/cpy2/cpy2.bin "$@"
WRAP
# rewrite: install binary as cpy2.bin
install -m 0755 bin/cpy2 "$TMP/usr/lib/cpy2/cpy2.bin"
chmod 755 "$TMP/usr/bin/cpy2"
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
Depends: libc6
Installed-Size: $SIZE
Homepage: https://github.com/MoonLite-Br/Cpy2
Description: Python-inspired scripting language in C11 (cpy2)
 Interpreter with standard library under /usr/lib/cpy2.
CTL
mkdir -p build
OUT="build/cpy2_${DEBVER}-1_${ARCH}.deb"
dpkg-deb --root-owner-group --build "$TMP" "/tmp/cpy2_${DEBVER}-1_${ARCH}.deb"
cp "/tmp/cpy2_${DEBVER}-1_${ARCH}.deb" "$OUT"
rm -rf "$TMP" "/tmp/cpy2_${DEBVER}-1_${ARCH}.deb"
ls -la "$OUT"
