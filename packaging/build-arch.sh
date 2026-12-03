#!/bin/sh
# Builds dist/sydb-<version>-1-any.pkg.tar.zst. Needs makepkg (pacman), normally
# run as a regular user; makepkg refuses to run as root.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
VERSION=$(tr -d '[:space:]' < "$ROOT/VERSION")
OUT=${OUT:-$ROOT/dist}
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT INT TERM

cp "$ROOT/packaging/arch/PKGBUILD" "$WORK/PKGBUILD"
cp "$ROOT/host/sydb.py" "$WORK/sydb.py"
cp "$ROOT/skills/sydb/SKILL.md" "$WORK/SKILL.md"
cp "$ROOT/README.md" "$WORK/README.md"
cp "$ROOT/LICENSE" "$WORK/LICENSE"

sed -i "s/^pkgver=.*/pkgver=$VERSION/" "$WORK/PKGBUILD"

( cd "$WORK" && makepkg --noconfirm --force --nodeps )

mkdir -p "$OUT"
cp "$WORK"/sydb-"$VERSION"-1-any.pkg.tar.* "$OUT/"
ls -l "$OUT"/sydb-"$VERSION"-1-any.pkg.tar.*
