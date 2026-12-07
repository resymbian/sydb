#!/bin/sh
# Builds and signs the installable phone package.
#
# It needs the Symbian command-line tools on PATH (makesis, signsis, rcomp)
# and a C preprocessor. The easiest way to get them is to run this script in
# the org's S60 3rd FP1 SDK image:
#
#   docker run --rm -v "$PWD:/work:z" -w /work \
#     -e EPOCROOT=/opt/symbian-sdks/s60_31/ \
#     -e PATH=/opt/symbian-tools/bin:/usr/bin:/bin \
#     notihelper-sdk:latest sh server/package.sh
#
# Output: dist/sydb-<version>.sisx and dist/sydbd.exe.
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/.." && pwd)
VERSION=$(tr -d '[:space:]' < "$ROOT/VERSION")
EPOCROOT=${EPOCROOT:?set EPOCROOT to the S60 SDK root}
EXE=${EXE:-$ROOT/build/sydbd.exe}
OUT=${OUT:-$ROOT/dist}

[ -s "$EXE" ] || { echo "package.sh: build $EXE first (server/build.sh)" >&2; exit 1; }
command -v makesis >/dev/null
command -v signsis >/dev/null
command -v rcomp >/dev/null
command -v cpp >/dev/null
command -v openssl >/dev/null

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT INT TERM

cp "$EXE" "$WORK/sydbd.exe"
cp "$HERE/sydbd.ini" "$WORK/sydbd.ini"
cp "$HERE/sydbd.pkg" "$WORK/sydbd.pkg"

# Compile the startup-list registration. rcomp wants a preprocessed file on
# stdin and -i only supplies the name used in diagnostics; passing the source
# as an argument silently produces an empty resource in this build.
cpp -P -I"$EPOCROOT/epoc32/include" "$HERE/sydbd_startup.rss" > "$WORK/sydbd_startup.i"
rcomp -u -i"$WORK/sydbd_startup.i" -o"$WORK/sydbd_startup.rsc" < "$WORK/sydbd_startup.i"
[ -s "$WORK/sydbd_startup.rsc" ]

cpp -P -I"$EPOCROOT/epoc32/include" "$HERE/sydbd_reg.rss" > "$WORK/sydbd_reg.i"
rcomp -u -i"$WORK/sydbd_reg.i" -o"$WORK/sydbd_reg.rsc" < "$WORK/sydbd_reg.i"
[ -s "$WORK/sydbd_reg.rsc" ]

cd "$WORK"
makesis sydbd.pkg sydb_unsigned.sis

# 1024-bit RSA, SHA-1 and no X.509 extensions: Symbian 9.x before v9.5 only
# verifies MD5/SHA-1, and the SDK's makekeys emits a bare certificate. The
# validity starts in 2000 so a phone whose RTC has reset still accepts it.
if [ ! -f "$ROOT/server/dev.key" ] || [ ! -f "$ROOT/server/dev.cer" ]; then
    cat > "$WORK/req.cnf" <<'EOF'
[req]
prompt = no
distinguished_name = dn
[dn]
EOF
    cat > "$WORK/ca.cnf" <<'EOF'
[ca]
default_ca = CA_default
[CA_default]
dir = /tmp/sydb-ca
database = $dir/index.txt
new_certs_dir = $dir/newcerts
serial = $dir/serial
default_md = sha1
policy = policy_any
[policy_any]
commonName = optional
organizationName = optional
organizationalUnitName = optional
countryName = optional
EOF
    rm -rf /tmp/sydb-ca
    mkdir -p /tmp/sydb-ca/newcerts
    : > /tmp/sydb-ca/index.txt
    echo 01 > /tmp/sydb-ca/serial
    openssl req -new -newkey rsa:1024 -nodes -keyout "$WORK/dev.key" \
        -out "$WORK/req.csr" -config "$WORK/req.cnf" \
        -subj "/CN=sydb/OU=Resymbian/O=Resymbian/C=ES"
    openssl ca -selfsign -batch -notext -config "$WORK/ca.cnf" \
        -keyfile "$WORK/dev.key" -in "$WORK/req.csr" -out "$WORK/dev.cer" \
        -startdate 000101000000Z -enddate 491231235959Z >/dev/null
    rm -rf /tmp/sydb-ca
else
    cp "$ROOT/server/dev.key" "$WORK/dev.key"
    cp "$ROOT/server/dev.cer" "$WORK/dev.cer"
fi

signsis sydb_unsigned.sis "sydb-$VERSION.sisx" dev.cer dev.key ""

mkdir -p "$OUT"
cp "sydb-$VERSION.sisx" "$OUT/"
cp "$WORK/sydbd.exe" "$OUT/"
ls -l "$OUT/sydb-$VERSION.sisx" "$OUT/sydbd.exe"
echo "Built $OUT/sydb-$VERSION.sisx"
