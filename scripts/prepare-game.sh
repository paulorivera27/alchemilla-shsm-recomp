#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Makes the game module of a packaged Alchemilla from the extracted game, with the tools of the package only.
# Usage: scripts/prepare-game.sh GAME BUILD PROGRAMS
#   GAME      folder of the extracted game
#   BUILD     folder that receives modules-o3/<disc ID>/<key>/g<disc ID>_recomp.so and active-module.txt
#   PROGRAMS  folder with dolrecomp, alchemilla-module-tables, clang and ld.lld
# While it runs, BUILD/modules-o3/<disc ID>/.prepare.<process ID>/ holds the number of files to compile in total and
# the finished ones in objects/. The module that was active before is removed at the end. A second run at the same time
# is refused. The manifest beside the module lists the instruction sets of this computer, by the names of the kernel and
# with the choice of launcher/game.cpp. An object gets its final name when it is complete.
#   JOBS=N    compilers run side by side (default: one for each processor and 900 MB of free memory)
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)

fail() {
  echo "error: $*" >&2
  exit 1
}

# explain FILE: gives the last lines of FILE as the reason of a failure, or the full disk when that is one; the unfinished
# files then make room for the message.
explain() {
  if [ "$(df -Pk "$OUT" | awk 'NR == 2 { print $4 }')" -lt 20000 ]; then
    rm -rf "${WORK:?}/objects" "${WORK:?}/code"
    echo "error: the disk is full: preparing the game needs 1 GB" >&2
  else
    tail -n 3 "$1" | sed "s/^/error: /" >&2
  fi
}

[ $# -eq 3 ] || { echo "usage: $0 GAME BUILD PROGRAMS" >&2; exit 2; }
GAME=$1 BUILD=$2 PROGRAMS=$3
for program in dolrecomp alchemilla-module-tables clang ld.lld; do
  [ -x "$PROGRAMS/$program" ] || fail "the package has no $program"
done
DOL=$GAME/sys/main.dol
[ -f "$DOL" ] && [ -f "$GAME/sys/boot.bin" ] || fail "no extracted game in $GAME"
ID=$(head -c 6 "$GAME/sys/boot.bin")
printf '%s\n' "$ID" | grep -Eqx '[A-Z0-9]{6}' || fail "the disc header in $GAME has no disc ID"
VERSION=$(cat "$ROOT/packaged")
CPU=$(sed -n 's/^model name[^:]*: *//p' /proc/cpuinfo | head -n 1)
SETS='s?sse|avx|fma|f16c|bmi|abm|movbe|v?aes|v?pclmul|sha|gfni|adx|popcnt|xop|tbm'
FEATURES=$(sed -n 's/^flags[^:]*: *//p' /proc/cpuinfo | head -n 1 | tr ' ' '\n' | grep -E "^($SETS)" | tr '\n' ' ')

mkdir -p "$BUILD/modules-o3/$ID"
OUT=$(cd "$BUILD/modules-o3/$ID" && pwd)
exec 9>"$OUT/.lock"
flock -n 9 || fail "the game is being prepared already"
ACTIVE=$(cat "$OUT/active-module.txt" 2>/dev/null || true)
for left in "${OUT:?}"/.prepare.* "${OUT:?}"/[0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f]*; do
  if [ -d "$left" ] && [ "$left" != "$(dirname "${ACTIVE:-/}")" ]; then
    rm -r "${left:?}"
  fi
done
WORK=$OUT/.prepare.$$
trap 'rm -rf "${WORK:?}" 2>/dev/null || { sleep 1; rm -rf "${WORK:?}"; }' EXIT
trap 'exit 1' HUP INT TERM
mkdir -p "$WORK/objects"

if [ -z "${JOBS:-}" ]; then
  JOBS=$(getconf _NPROCESSORS_ONLN)
  MEMORY=$(sed -n 's/^MemAvailable: *\([0-9]*\) kB/\1/p' /proc/meminfo)
  FIT=$((${MEMORY:-900000} / 900000))
  [ "$FIT" -ge "$JOBS" ] || JOBS=$FIT
  [ "$JOBS" -ge 1 ] || JOBS=1
fi

echo "Translating the game's program"
env -u DOLRECOMP_C_CHUNK_INSTRUCTIONS -u DOLRECOMP_DISPATCH_LOOKUP \
  DOLRECOMP_CALLSITE_HOOKS=1 DOLRECOMP_UNSAFE_DIRECT_CALLS=1 \
  "$PROGRAMS/dolrecomp" "-j$JOBS" --backend=c --cpu broadway "$DOL" "$ID" "$WORK/code" >"$WORK/dolrecomp.log" 2>&1 ||
  { explain "$WORK/dolrecomp.log"; fail "the game's program could not be translated"; }
CODE=$WORK/code/${ID}_generated
STEM=$ID
if [ ! -f "$CODE/$STEM.h" ]; then
  CODE=$WORK/code/generated
  STEM=generated
fi
[ -f "$CODE/$STEM.h" ] || fail "the translation wrote no header"
[ "$STEM" = generated ] || cp "$CODE/$STEM.h" "$CODE/generated.h"
[ -f "$CODE/${STEM}_smc.txt" ] || : >"$CODE/${STEM}_smc.txt"
"$PROGRAMS/alchemilla-module-tables" "$CODE/generated.h" "$CODE/${STEM}_smc.txt" "$DOL" "$WORK/module_tables.inc"

echo "Compiling for this computer, $JOBS at a time"
MODULE=$ROOT/module
CORE=$MODULE/runtime/src/core
CLANG=$PROGRAMS/clang
export WORK CLANG MODULE CODE ID
# shellcheck disable=SC2016
COMPILE='name=$(basename "$1" .c)
"$CLANG" -nostdinc -isystem "$MODULE/compiler/include" -isystem "$MODULE/include" -march=native -std=gnu11 -O3 \
  -DNDEBUG -fPIC -fvisibility=hidden -fno-stack-protector -ffp-contract=off -fno-fast-math -w \
  -DMODULE_GAME_ID="\"$ID\"" -DDOLRECOMP_CPU_HEADER="\"core/cpu.h\"" \
  -I"$CODE" -I"$MODULE/runtime/include" -I"$MODULE/abi" -I"$WORK" -c "$1" -o "$WORK/$name.part" 2>"$WORK/$name.log" &&
  mv "$WORK/$name.part" "$WORK/objects/$name.o" 2>>"$WORK/$name.log" && exit 0
status=$?
grep -iE "error|space|memory" "$WORK/$name.log" | head -n 2 | sed "s/^/error: /" >&2
[ "$status" -le 128 ] || echo "error: the compiler was stopped; memory may have run out" >&2
exit 255'
{
  ls -S "$CODE"/chunks/*.c
  for file in "$MODULE/template/module_export.c" "$CORE/cpu.c" "$CORE/cpu_exception.c" "$CORE/cpu_interpreter.c" \
    "$CORE/cpu_interpreter_table.c" "$CORE/cpu_interpreter_float.c" "$CORE/cpu_interpreter_integer.c"; do
    echo "$file"
  done
} >"$WORK/files"
wc -l <"$WORK/files" >"$WORK/total.new"
mv "$WORK/total.new" "$WORK/total"
tr '\n' '\0' <"$WORK/files" | xargs -0 -n 1 -P "$JOBS" nice sh -c "$COMPILE" compile ||
  { explain /dev/null; fail "the game could not be compiled"; }

NAME=g${ID}_recomp.so
"$PROGRAMS/ld.lld" -shared "--version-script=$MODULE/template/module.exports" -o "$WORK/$NAME" \
  "$WORK"/objects/*.o 2>"$WORK/link.log" ||
  { explain "$WORK/link.log"; fail "the game could not be linked"; }
trap '' HUP INT TERM
KEY=$({ printf '%s\n%s\n%s\n' "$VERSION" "$CPU" "$$"; date +%s; } | sha256sum | cut -c1-16)
mkdir "$OUT/$KEY"
mv "$WORK/$NAME" "$OUT/$KEY/$NAME"
cp "$DOL" "$OUT/$KEY/main.dol"
printf 'disc_id=%s\nflags=compile:-O3\nversion=%s\ncpu=%s\nfeatures=%s\n' "$ID" "$VERSION" "$CPU" "$FEATURES" \
  >"$OUT/$KEY/manifest.txt"
printf '%s\n' "$OUT/$KEY/$NAME" >"$OUT/active-module.new"
mv "$OUT/active-module.new" "$OUT/active-module.txt"
BEFORE=$OUT/$(basename "$(dirname "${ACTIVE:-/}")")
if [ -n "$ACTIVE" ] && [ "$BEFORE/$NAME" = "$ACTIVE" ] && [ -d "$BEFORE" ]; then
  rm -r "${BEFORE:?}"
fi
echo "The game is ready"
