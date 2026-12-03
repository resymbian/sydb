#!/bin/sh
# Builds the host packages that this machine can produce. The SISX is separate
# (server/package.sh) because it needs the S60 SDK.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)

sh "$ROOT/packaging/build-deb.sh"
sh "$ROOT/packaging/build-arch.sh"
sh "$ROOT/packaging/build-rpm.sh"

cd "$ROOT/dist"
set --
for f in sydb-*.sisx sydb_*.deb sydb-*.rpm sydb-*.pkg.tar.*; do
    [ -e "$f" ] && set -- "$@" "$f"
done
if [ "$#" -gt 0 ]; then
    sha256sum "$@" > SHA256SUMS
    cat SHA256SUMS
fi
