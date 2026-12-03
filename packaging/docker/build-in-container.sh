#!/bin/sh
# Runs as uid 10001 inside the image. /src is the read-only checkout and /out
# receives the signed SISX and the bare EXE. No SDK files are written outside
# the container.
set -eu

: "${EPOCROOT:?EPOCROOT is not set}"

SRC=${SRC:-/src}
OUT=${OUT:-/out}
WORK=${WORK:-/work/build}

command -v makesis >/dev/null
command -v signsis >/dev/null
command -v rcomp >/dev/null
command -v cpp >/dev/null
command -v elftran >/dev/null

[ -f "$SRC/server/sydbd.cpp" ]
[ -f "$SRC/server/sydbd.pkg" ]

rm -rf "$WORK"
mkdir -p "$WORK" "$OUT"
cp -a "$SRC"/. "$WORK"/
rm -rf "$WORK/.git" "$WORK/build" "$WORK/dist" "$WORK/sdk"
cd "$WORK"

# The S60 image carries GCCE 3.4.3 and the native GnuPoc tools; server/build.sh
# probes which warning switches that compiler understands.
export PATH=/opt/symbian-tools/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
S60SDK="$EPOCROOT/epoc32" \
GCC14=/opt/symbian-tools/bin/arm-none-symbianelf \
ELF2E32=/opt/symbian-tools/bin/elf2e32 \
    bash server/build.sh

# A package with a zero Secure ID installs but never starts, so assert the
# UID triple before signing.
elftran -dump h build/sydbd.exe > /tmp/sydbd.e32
grep -Eq 'Uids:[[:space:]]+1000007a 00000000 e0001dc0' /tmp/sydbd.e32

sh server/package.sh

# Prove the signature is present (signsis -o prints the issuer).
signsis -o "dist/sydb-$(cat VERSION).sisx" > /tmp/sydbd.signature
grep -q "Issued by" /tmp/sydbd.signature

cp "dist/sydb-$(cat VERSION).sisx" "$OUT"/
cp build/sydbd.exe "$OUT"/
ls -l "$OUT"
