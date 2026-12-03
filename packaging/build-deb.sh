#!/bin/sh
# Builds dist/sydb_<version>_all.deb. Needs dpkg-deb (Debian/Ubuntu or the
# dpkg package elsewhere) and nothing else.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
VERSION=$(tr -d '[:space:]' < "$ROOT/VERSION")
OUT=${OUT:-$ROOT/dist}
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT INT TERM

mkdir -p "$WORK/DEBIAN" "$WORK/usr/bin" "$WORK/usr/share/sydb/skill" \
    "$WORK/usr/share/doc/sydb" "$WORK/usr/share/licenses/sydb"
install -m 0755 "$ROOT/host/sydb.py" "$WORK/usr/bin/sydb"
install -m 0644 "$ROOT/skills/sydb/SKILL.md" "$WORK/usr/share/sydb/skill/SKILL.md"
install -m 0644 "$ROOT/README.md" "$WORK/usr/share/doc/sydb/README.md"
install -m 0644 "$ROOT/LICENSE" "$WORK/usr/share/licenses/sydb/LICENSE"

SIZE=$(du -sk "$WORK/usr" | cut -f1)
cat > "$WORK/DEBIAN/control" <<EOF
Package: sydb
Version: $VERSION
Section: utils
Priority: optional
Architecture: all
Depends: python3 (>= 3.6)
Installed-Size: $SIZE
Maintainer: resymbian <github@inled.es>
Homepage: https://github.com/resymbian/sydb
Description: adb-like control of a Symbian phone (host CLI)
 sydb talks to sydbd.exe on a Nokia/Symbian phone over Wi-Fi or a serial
 socket. It lists, pulls and pushes files with CRC-32 verification, captures
 the screen as BMP and injects key presses. Authentication is a shared
 token with an HMAC-SHA256 challenge/response.
 .
 This package contains the Python host CLI and the bundled AI-agent skill
 (sydb skill).
EOF

( cd "$WORK" && find usr -type f -print0 | xargs -0 md5sum > DEBIAN/md5sums )
chmod 0644 "$WORK/DEBIAN/control" "$WORK/DEBIAN/md5sums"

mkdir -p "$OUT"
dpkg-deb --build --root-owner-group "$WORK" "$OUT/sydb_${VERSION}_all.deb" >/dev/null
ls -l "$OUT/sydb_${VERSION}_all.deb"
