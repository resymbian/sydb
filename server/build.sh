#!/usr/bin/env bash
# Builds sydbd.exe against the S60 3rd FP1 (Symbian 9.2) SDK, host only (GCC symbianelf +
# elf2e32_next). Same recipe as qembian's src/n95apps/devagent/build.sh.
#
#   S60SDK=/path/to/S60_3rd_FP1/Epoc32 GCC14=/path/to/arm-none-symbianelf \
#   ELF2E32=/path/to/elf2e32_next server/build.sh
#
# Output: build/sydbd.exe (All-TCB; see docs/protocol.md for the capabilities a signed build needs).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
SDK="${S60SDK:-$HOME/work/S60_3rd_FP1/Epoc32}"
GCC="${GCC14:-$HOME/gcc-builds/gcc-14.2.0/bin/arm-none-symbianelf}"
E2E="${ELF2E32:-$HOME/work/elf2e32_next/elf2e32_next_release}"
LIBDIR="$SDK/release/armv5/lib"
OUT="$ROOT/build"
OBJ="$OUT/obj"
mkdir -p "$OUT" "$OBJ"
OPT=(-O2)
[ "${1:-}" = "--debug" ] && OPT=(-O0 -g)
sed 's#"\.\.\\symcpp\.h"#<symcpp.h>#' "$SDK/include/gcce/gcce.h" > "$OBJ/gcce_fixed.h"
CXXFLAGS=(
  -c -march=armv5t -marm -mthumb-interwork -mfloat-abi=soft "${OPT[@]}" -std=gnu++98
  -nostdinc -fno-exceptions -fno-rtti -fshort-wchar
  -fno-strict-aliasing -fno-builtin
  -D__SYMBIAN32__ -D__EPOC32__ -D__MARM__ -D__MARM_ARMV5__ -D__EABI__ -D__GCCE__
  -D__EXE__ -D_UNICODE -DNDEBUG -D_UREL
  -D__PRODUCT_INCLUDE__="\"$SDK/include/variant/symbian_os_v9.2.hrh\""
  -include "$OBJ/gcce_fixed.h"
  -I"$SDK/include" -I"$SDK/include/variant" -I"$SDK/include/gcce"
)
# The S60 GCCE 3.4.3 lacks a few warning/codegen switches that GCC 14 accepts.
for opt in -fno-threadsafe-statics -Wno-attributes -Wno-narrowing -Wno-return-local-addr; do
  if echo 'int sydb_probe;' | "$GCC-g++" "$opt" -x c++ -c -o /dev/null - >/dev/null 2>&1; then
    CXXFLAGS+=("$opt")
  fi
done
LIBGCC="$("$GCC-g++" -march=armv5t -mfloat-abi=soft -print-libgcc-file-name)"
"$GCC-as" -march=armv5t -mfloat-abi=soft -o "$OBJ/startup.o" "$HERE/startup.s"
# elf2e32 finds each import as <name>{000a0000}.dso in one directory; add the SDK libraries and
# uppercase aliases (the SDK installer writes some names lowercased).
LIBS="$OBJ/lib"
rm -rf "$LIBS"; mkdir -p "$LIBS"; ln -s "$LIBDIR"/* "$LIBS/"
for lib in "$LIBS"/*; do
  n=$(basename "$lib")
  case "$n" in *"{"*) ;; *) continue ;; esac
  up=$(printf '%s' "${n%%\{*}" | tr '[:lower:]' '[:upper:]'){${n#*\{}
  [ -e "$LIBS/$up" ] || ln -s "$lib" "$LIBS/$up"
done

NAME=sydbd
APPUID=0xE0001DC0
"$GCC-g++" "${CXXFLAGS[@]}" -o "$OBJ/$NAME.o" "$HERE/$NAME.cpp"
link="$NAME{000a0000}[${APPUID#0x}].exe"
"$GCC-ld" --target1-abs --no-undefined -nostdlib -shared -Ttext 0x8000 -Tdata 0x400000 \
  --default-symver --entry _E32Startup -u _E32Startup -soname "$link" \
  "$OBJ/startup.o" "$OBJ/$NAME.o" \
  "$LIBDIR/euser.dso" "$LIBDIR/efsrv.dso" "$LIBDIR/esock.dso" "$LIBDIR/insock.dso" \
  "$LIBDIR/ws32.dso" "$LIBDIR/fbscli.dso" "$LIBDIR/hal.dso" "$LIBDIR/random.dso" \
  "$LIBDIR/aknnotify.dso" "$LIBDIR/bluetooth.dso" "$LIBDIR/centralrepository.dso" \
  "$LIBDIR/scppnwdl.dso" "$LIBDIR/drtaeabi.dso" "$LIBDIR/dfpaeabi.dso" \
  "$LIBGCC" -Map "$OBJ/$NAME.map" -o "$OBJ/$NAME.elf"
"$E2E" --elfinput="$OBJ/$NAME.elf" --output="$OUT/$NAME.exe" --targettype=EXE --linkas="$link" \
  --uid1=0x1000007a --uid2=0x00000000 --uid3=$APPUID --sid=$APPUID --vid=0x0 \
  --capability="All-TCB" --fpu=softvfp --heap=0x2000,0x400000 --stack=0x10000 \
  --libpath="$LIBS" --compressionmethod=none >/dev/null
ls -la "$OUT/$NAME.exe"
