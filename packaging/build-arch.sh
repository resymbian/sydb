#!/bin/sh
# Builds dist/sydb-<version>-1-any.pkg.tar.zst. Needs makepkg (pacman), normally
# run as a regular user; makepkg refuses to run as root.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)

# Arch is not the host everywhere (CI runs Ubuntu), so fall back to a
# throw-away Arch container and run this same script as a normal user.
if ! command -v makepkg >/dev/null 2>&1; then
    if command -v docker >/dev/null 2>&1; then
        OUT=${OUT:-$ROOT/dist}
        mkdir -p "$OUT"
        docker run --rm -v "$ROOT:/src:ro,z" -v "$OUT:/out:z" archlinux:latest sh -c \
            'pacman -Sy --noconfirm --needed base-devel python >/dev/null &&
             useradd -m builder &&
             cp -a /src /work && chown -R builder /work &&
             mkdir -p /tmp/out && chown builder /tmp/out &&
             su builder -c "OUT=/tmp/out sh /work/packaging/build-arch.sh" &&
             cp /tmp/out/* /out/ && chown --reference=/out /out/*'
        exit $?
    fi
    echo "build-arch.sh: install makepkg (pacman) or docker" >&2
    exit 1
fi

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
