#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds one recompiled game module: DolRecomp turns the game's executable into C, and RecompCore's module template
# compiles that with the processor runtime into a library.
# The steps, the compiler flags and the output layout follow the port tool of ModernGekko (GPL-3.0-or-later), which
# this script replaces; it was written anew as a shell script.
# Usage:
#   scripts/module-build.sh build RECOMPILER GAME LEVEL OUTPUT TOOLCHAIN MARCH [FLAGS]
#                                     builds the extracted game GAME with the DolRecomp program RECOMPILER and extra
#                                     compiler flags; TOOLCHAIN is clang or gcc. The module always carries line tables
#                                     (clang -gline-tables-only, gcc -g1), so profiles map its code to the generated
#                                     source lines; LDFLAGS is not used. The result is
#                                     OUTPUT/<disc ID>/<game>-<key>/g<disc ID>_recomp.so with its manifest.txt, and
#                                     OUTPUT/<disc ID>/active-module.txt names it. The key changes with everything the
#                                     manifest lists, the CPU features MARCH stands for included; a module that exists
#                                     is not built again
#   scripts/module-build.sh target TOOLCHAIN MARCH
#                                     prints a digest of every macro the compiler predefines for MARCH
#   scripts/module-build.sh settings  prints the recompiler settings
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
RECOMPCORE=$ROOT/extern/RecompCore
RUNTIME_FOLDERS="module-template GXRuntime/src/core GXRuntime/include Source/Core/Core/PowerPC/StaticRecomp"
SETTINGS="DOLRECOMP_CALLSITE_HOOKS=1 DOLRECOMP_UNSAFE_DIRECT_CALLS=1"

fail() {
  echo "error: $*" >&2
  exit 1
}

# target_digest TOOLCHAIN MARCH: prints 16 hexadecimal digits that change with the CPU features MARCH stands for.
target_digest() {
  macros=$("$1" "-march=$2" -dM -E -x c /dev/null) || return 1
  printf '%s\n' "$macros" | sha256sum | cut -c1-16
}

# sha256 FILE: prints the file's SHA-256, or fails when it cannot be read.
sha256() {
  sum=$(sha256sum "$1") || return 1
  echo "${sum%% *}"
}

# runtime_digest: prints the SHA-256 over the names and contents of RecompCore's files that a module is built from, or
# fails when one cannot be read.
runtime_digest() (
  cd "$RECOMPCORE" || return 1
  files=$(find $RUNTIME_FOLDERS -type f) || return 1
  sums=$(printf '%s\n' "$files" | LC_ALL=C sort | tr '\n' '\0' | xargs -0 sha256sum) || return 1
  printf '%s\n' "$sums" | sha256sum | cut -d' ' -f1
)

# manifest: prints what the module is made from; its digest is the key in the module's folder name.
manifest() {
  echo "disc_id=$ID"
  echo "dol_sha256=$GAME_HASH"
  echo "dolrecomp_binary_sha256=$RECOMPILER_HASH"
  echo "settings=$SETTINGS"
  echo "compiler=$COMPILER"
  echo "architecture=$(uname -m)"
  echo "flags=compile:-O$LEVEL"
  echo "runtime_sources=$RUNTIME_HASH"
  echo "cflags=$MODULE_CFLAGS"
}

# recompile: writes the game's C code to $WORK/dolrecomp-output, under the names the module template reads. Other
# settings DolRecomp takes from the environment are not passed on, since the manifest does not list them.
recompile() {
  rm -rf "$WORK/dolrecomp-output"
  env -u DOLRECOMP_C_CHUNK_INSTRUCTIONS -u DOLRECOMP_DISPATCH_LOOKUP $SETTINGS \
    "$RECOMPILER" "-j$JOBS" --backend=c --cpu broadway "$DOL" "$ID" "$WORK/dolrecomp-output"
  GENERATED=$WORK/dolrecomp-output/${ID}_generated
  STEM=$ID
  if [ ! -f "$GENERATED/$STEM.h" ]; then
    GENERATED=$WORK/dolrecomp-output/generated
    STEM=generated
  fi
  [ -f "$GENERATED/$STEM.h" ] || fail "DolRecomp wrote no header in $WORK/dolrecomp-output"
  if [ "$STEM" != generated ]; then
    cp "$GENERATED/$STEM.h" "$GENERATED/generated.h"
    [ ! -f "$GENERATED/${STEM}_smc.txt" ] || cp "$GENERATED/${STEM}_smc.txt" "$GENERATED/generated_smc.txt"
  fi
  [ -f "$GENERATED/generated_smc.txt" ] || : >"$GENERATED/generated_smc.txt"
  cp "$DOL" "$GENERATED/main.dol"
}

# compile: builds the module template with the generated code in $WORK/module-build.
compile() {
  env -u LDFLAGS CFLAGS="$MODULE_CFLAGS" CMAKE_NINJA_FORCE_RESPONSE_FILE=1 \
    cmake -S "$RECOMPCORE/module-template" -B "$WORK/module-build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER="$TOOLCHAIN" -DGAME_ID="$ID" -DGENERATED_DIR="$GENERATED" \
    -DGXRUNTIME_DIR="$RECOMPCORE/GXRuntime" -DRECOMPCORE_MODULE_OPT_LEVEL="$LEVEL" \
    -DCHASSIS_ABI_DIR="$RECOMPCORE/Source/Core/Core/PowerPC/StaticRecomp"
  cmake --build "$WORK/module-build" -j "$JOBS"
}

# build_module: builds the module unless it exists, and makes it the active one.
build_module() {
  DOL=$GAME/sys/main.dol
  [ -x "$RECOMPILER" ] || fail "no recompiler $RECOMPILER"
  [ -f "$DOL" ] && [ -f "$GAME/sys/boot.bin" ] || fail "no extracted game in $GAME"
  ID=$(head -c 6 "$GAME/sys/boot.bin")
  printf '%s\n' "$ID" | grep -Eqx '[A-Z0-9]{6}' || fail "the disc header in $GAME has no disc ID"
  case "$TOOLCHAIN" in
    clang) LINE_TABLES=-gline-tables-only ;;
    gcc) LINE_TABLES=-g1 ;;
    *) fail "TOOLCHAIN takes clang and gcc, not '$TOOLCHAIN'" ;;
  esac
  COMPILER=$("$TOOLCHAIN" --version) || fail "$TOOLCHAIN does not run"
  COMPILER=$(printf '%s' "$COMPILER" | tr '\n' ';')
  TARGET=$(target_digest "$TOOLCHAIN" "$MARCH") || fail "$TOOLCHAIN cannot compile for -march=$MARCH"
  MODULE_CFLAGS="-march=$MARCH -DMODULE_TARGET_$TARGET $LINE_TABLES${FLAGS:+ $FLAGS}"
  GAME_HASH=$(sha256 "$DOL") || fail "cannot read $DOL"
  RECOMPILER_HASH=$(sha256 "$RECOMPILER") || fail "cannot read $RECOMPILER"
  RUNTIME_HASH=$(runtime_digest) || fail "cannot read the runtime sources in $RECOMPCORE"
  JOBS=$(nproc)

  KEY=$(manifest | sha256sum | cut -c1-16)
  mkdir -p "$OUTPUT/$ID/$GAME_HASH-$KEY"
  WORK=$(cd "$OUTPUT/$ID/$GAME_HASH-$KEY" && pwd)
  NAME=g${ID}_recomp.so
  if [ -f "$WORK/manifest.txt" ] && [ -f "$WORK/$NAME" ]; then
    echo "game module is up to date: $WORK/$NAME"
  else
    recompile
    compile
    cp "$WORK/module-build/$NAME" "$WORK/$NAME"
    manifest >"$WORK/manifest.new"
    mv "$WORK/manifest.new" "$WORK/manifest.txt"
    echo "built game module: $WORK/$NAME"
  fi
  echo "$OUTPUT/$ID/$GAME_HASH-$KEY/$NAME" >"$OUTPUT/$ID/active-module.new"
  mv "$OUTPUT/$ID/active-module.new" "$OUTPUT/$ID/active-module.txt"
}

case "$1" in
  settings) echo "$SETTINGS" ;;
  target) target_digest "$2" "$3" ;;
  build)
    RECOMPILER=$2 GAME=$3 LEVEL=$4 OUTPUT=$5 TOOLCHAIN=$6 MARCH=$7 FLAGS=$8
    build_module
    ;;
  *)
    echo "usage: scripts/module-build.sh build RECOMPILER GAME LEVEL OUTPUT TOOLCHAIN MARCH [FLAGS] | target TOOLCHAIN MARCH | settings" >&2
    exit 2
    ;;
esac
