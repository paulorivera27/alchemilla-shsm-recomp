#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds the DolRecomp tool, the native runner and the recompiled game module on Linux.
# Output: build/linux-<arch>/. Extracts the disc from private/ first if needed (scripts/extract-disc.sh).
# Installs the repository's git hooks (scripts/install-hooks.sh) when run inside a git checkout.
# Needs: cmake ninja clang lld git python3 (see lib/ModernGekko for the rest) and, for the Aurora graphics backend the
# runner links, SDL3, libxxhash, GoogleTest, abseil, zlib, libpng, freetype, sqlite3 and zstd. The first configure
# downloads only Aurora's prebuilt Dawn package, imgui and Tracy into the build tree.
# Tuning (environment):
#   MARCH=native        CPU target for the game module
#   MODULES=3           game modules to build: 3 (optimised, build/.../modules-o3; the runner's default) and, on
#                       request, 0 (unoptimised, build/.../modules; the runner falls back to it when no level 3 module
#                       is recorded); "0" alone for a faster first build, "0 3" for both
#   TOOLCHAIN=clang     compiler for the game module; clang adds link-time optimisation, gcc does not
#   TARGETS=...         cmake targets to build (default: moderngekko-port thawmere-native)
#   KEEP_MODULES=2      game module builds kept per level after a build: the active one and the newest others; older
#                       ones (each keeps its whole build tree) are removed; other folders there (such as the profile
#                       workspace) are never touched
# The game module always carries line tables (clang -gline-tables-only, gcc -g1), so profiles map its code to the
# generated source lines.
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
OUT=build/linux-$(uname -m)
MARCH=${MARCH:-native}
TOOLCHAIN=${TOOLCHAIN:-clang}
LINE_TABLES=-gline-tables-only
[ "$TOOLCHAIN" = gcc ] && LINE_TABLES=-g1
export CC=${CC:-clang} CXX=${CXX:-clang++}
if [ -n "$OPT_LEVEL" ]; then
  echo "error: OPT_LEVEL is no longer a setting; use MODULES (MODULES=0 for a faster first build)" >&2
  exit 1
fi
KEEP_MODULES=${KEEP_MODULES:-2}
case "$KEEP_MODULES" in
  '' | *[!0-9]* | 0*) echo "error: KEEP_MODULES takes a number of 1 or more without leading zeros, not '$KEEP_MODULES'" >&2; exit 1 ;;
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
cmake --build "$OUT" --target ${TARGETS:-moderngekko-port thawmere-native}

set -f
for LEVEL in ${MODULES:-3}; do
  DIR=modules
  [ "$LEVEL" = 3 ] && DIR=modules-o3
  DOLRECOMP_CALLSITE_HOOKS=1 DOLRECOMP_UNSAFE_DIRECT_CALLS=1 CFLAGS="-march=$MARCH $LINE_TABLES" \
    "$OUT/lib/ModernGekko/moderngekko-port" build "$GAME" --backend c --toolchain "$TOOLCHAIN" \
    --opt-level "$LEVEL" --output "$OUT/$DIR"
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
    printf '%s\n' "${d##*/}" | grep -Eq '^[0-9a-f]{64}-[0-9a-f]{16}$' && [ -f "$d/manifest.txt" ] || continue
    [ "$d" = "$ACTIVE_DIR" ] && continue
    if [ "$KEPT" -lt "$KEEP_MODULES" ]; then
      KEPT=$((KEPT + 1))
      continue
    fi
    echo "removing old game module build $d"
    rm -rf "$d"
  done
done
