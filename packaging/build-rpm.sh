#!/bin/sh
# Builds dist/sydb-<version>-1.*.noarch.rpm.
#
# With rpmbuild installed it builds directly. Otherwise, if docker is
# available, it runs the same script in a throw-away Fedora container (the
# image pulls rpm-build on first use).
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)

if [ "${1:-}" != "--inside" ]; then
    if command -v rpmbuild >/dev/null 2>&1; then
        exec sh "$0" --inside
    fi
    if command -v docker >/dev/null 2>&1; then
        OUT=${OUT:-$ROOT/dist}
        mkdir -p "$OUT"
        docker run --rm -e OUT=/out \
            -v "$ROOT:/src:ro,z" -v "$OUT:/out:z" \
            fedora:latest sh -c \
            'dnf -y -q install rpm-build >/dev/null && sh /src/packaging/build-rpm.sh --inside'
        exit $?
    fi
    echo "build-rpm.sh: install rpm-build or docker" >&2
    exit 1
fi

VERSION=$(tr -d '[:space:]' < "$ROOT/VERSION")
OUT=${OUT:-$ROOT/dist}
TOP=$(mktemp -d)
trap 'rm -rf "$TOP"' EXIT INT TERM

mkdir -p "$TOP/SOURCES" "$TOP/SPECS" "$TOP/BUILD" "$TOP/RPMS" "$TOP/SRPMS"
cp "$ROOT/host/sydb.py" "$TOP/SOURCES/sydb.py"
cp "$ROOT/skills/sydb/SKILL.md" "$TOP/SOURCES/SKILL.md"
cp "$ROOT/README.md" "$TOP/SOURCES/README.md"
cp "$ROOT/LICENSE" "$TOP/SOURCES/LICENSE"
sed "s/^Version:.*/Version:        $VERSION/" \
    "$ROOT/packaging/rpm/sydb.spec" > "$TOP/SPECS/sydb.spec"

rpmbuild --define "_topdir $TOP" -bb "$TOP/SPECS/sydb.spec" >/dev/null

mkdir -p "$OUT"
find "$TOP/RPMS" -name '*.rpm' -exec cp {} "$OUT/" \;
# The container may run as root; hand the files back with the mount's owner so
# a later job on the runner can write next to them.
chown --reference="$OUT" "$OUT"/*.rpm 2>/dev/null || true
ls -l "$OUT"/*.noarch.rpm
