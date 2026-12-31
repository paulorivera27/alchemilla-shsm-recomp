#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds the DolRecomp tool, the native runner, the launcher and the recompiled game module on Linux.
# Output: build/linux-<arch>/. Extracts the disc from private/ first if needed (scripts/extract-disc.sh).
# Installs the repository's git hooks (scripts/install-hooks.sh) when run inside a git checkout.
# Needs: cmake ninja clang lld git python3 and, for the Aurora graphics backend the runner links, libxxhash,
# GoogleTest, abseil, zlib, libpng, freetype, sqlite3 and zstd. The first configure downloads Aurora's prebuilt Dawn
# package, imgui, RmlUi and Tracy into the build tree, and SDL3, zlib-ng and fmt when the system's is missing or too
# old.
# Tuning (environment):
#   MARCH=native        CPU target for the game module
#   MODULES=3           game modules to build: 3 (optimised, build/.../modules-o3; the runner's default) and, on
#                       request, 0 (unoptimised, build/.../modules; the runner falls back to it when no level 3 module
#                       is recorded); "0" alone for a faster first build, "0 3" for both
#   TOOLCHAIN=clang     compiler for the game module; clang adds link-time optimisation, gcc does not
#   TARGETS=...         cmake targets to build (default: dolrecomp alchemilla-native alchemilla-launcher)
#   PGO=1               1 optimises the level 3 module with the profile of scripts/module-profile.sh when there is a
#                       matching one, and says so when there is not; 0 ignores the profile
#   KEEP_MODULES=2      game module builds kept per level after a build: the active one and the newest others; older
#                       ones (each keeps its whole build tree) and the trees of failed module builds are removed; other
#                       folders there are never touched
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
OUT=build/linux-$(uname -m)
unset ALCHEMILLA_DATA
MARCH=${MARCH:-native}
TOOLCHAIN=${TOOLCHAIN:-clang}
export CC=${CC:-clang} CXX=${CXX:-clang++}
if [ -n "$OPT_LEVEL" ]; then
  echo "error: OPT_LEVEL is not a setting; use MODULES (MODULES=0 for a faster first build)" >&2
  exit 1
fi
KEEP_MODULES=${KEEP_MODULES:-2}
case "$KEEP_MODULES" in
  '' | *[!0-9]* | 0*) echo "error: KEEP_MODULES takes a number of 1 or more without leading zeros, not '$KEEP_MODULES'" >&2; exit 1 ;;
esac
PGO=${PGO:-1}
case "$PGO" in
  0 | 1) ;;
  *) echo "error: PGO takes 0 or 1, not '$PGO'" >&2; exit 1 ;;
esac
set -f
for LEVEL in ${MODULES:-3}; do
  case "$LEVEL" in
    0 | 3) ;;
    *) echo "error: MODULES takes 0 and 3, not '$LEVEL'" >&2; exit 1 ;;
  esac
done
set +f

GAME=
for d in private/extracted/*/; do
  [ -f "${d}sys/main.dol" ] && GAME=${d%/} && break
done
if [ -z "$GAME" ]; then
  scripts/extract-disc.sh
  for d in private/extracted/*/; do
    [ -f "${d}sys/main.dol" ] && GAME=${d%/} && break
  done
fi
[ -n "$GAME" ] || { echo "error: no extracted game with sys/main.dol under private/extracted" >&2; exit 1; }
DISC_ID=$(basename "$GAME")
case "$DISC_ID" in
  [A-Z0-9][A-Z0-9][A-Z0-9][A-Z0-9] | [A-Z0-9][A-Z0-9][A-Z0-9][A-Z0-9][A-Z0-9][A-Z0-9]) ;;
  *) echo "error: '$DISC_ID' is not a disc ID" >&2; exit 1 ;;
esac

git rev-parse --git-dir >/dev/null 2>&1 && scripts/install-hooks.sh >/dev/null

scripts/apply-patches.sh

cmake -S . -B "$OUT" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DGAME_DISC_ID="$DISC_ID" \
  -DCMAKE_C_FLAGS="-march=$MARCH" -DCMAKE_CXX_FLAGS="-march=$MARCH"
cmake --build "$OUT" --target ${TARGETS:-dolrecomp alchemilla-native alchemilla-launcher}

# build_module LEVEL DIR [FLAGS]: builds the game module of one level into build/.../DIR with extra compiler flags.
build_module() {
  scripts/module-build.sh build "$OUT/extern/DolRecomp/dolrecomp" "$GAME" "$1" "$OUT/$2" "$TOOLCHAIN" "$MARCH" "$3"
}

PROFILE_FLAGS=
if [ "$PGO" = 0 ]; then
  PROFILE_NOTE="PGO=0"
elif [ "$TOOLCHAIN" != clang ]; then
  PROFILE_NOTE="only clang uses the profile, not $TOOLCHAIN"
elif PROFILE_FLAGS=$(OUT=$OUT MARCH=$MARCH scripts/module-profile.sh flags); then
  PROFILE_NOTE=
else
  PROFILE_NOTE=$PROFILE_FLAGS
  PROFILE_FLAGS=
fi

trap 'exit 130' INT
trap 'exit 143' TERM
set -f
for LEVEL in ${MODULES:-3}; do
  if [ "$LEVEL" = 0 ]; then
    build_module 0 modules
  elif [ -z "$PROFILE_FLAGS" ]; then
    build_module 3 modules-o3
    echo "level 3 game module built without a profile: $PROFILE_NOTE"
  elif build_module 3 modules-o3 "$PROFILE_FLAGS"; then
    echo "level 3 game module built with the recorded profile"
  else
    echo "warning: the build with the profile failed; building the level 3 game module without it" >&2
    build_module 3 modules-o3
  fi
done
set +f

for LEVEL in ${MODULES:-3}; do
  DIR=modules
  [ "$LEVEL" = 3 ] && DIR=modules-o3
  ACTIVE=$(cat "$OUT/$DIR/$DISC_ID/active-module.txt" 2>/dev/null || true)
  [ -n "$ACTIVE" ] && [ -f "$ACTIVE" ] || continue
  ACTIVE_DIR=$(cd "$(dirname "$ACTIVE")" && pwd)
  KEPT=1
  for d in $(ls -1td "$OUT/$DIR/$DISC_ID"/*/); do
    d=$(cd "$d" && pwd)
    printf '%s\n' "${d##*/}" | grep -Eq '^[0-9a-f]{64}-[0-9a-f]{16}$' || continue
    [ "$d" = "$ACTIVE_DIR" ] && continue
    if [ -f "$d/manifest.txt" ] && [ "$KEPT" -lt "$KEEP_MODULES" ]; then
      KEPT=$((KEPT + 1))
      continue
    fi
    echo "removing old game module build $d"
    rm -rf "$d"
  done
done
