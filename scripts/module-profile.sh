#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Makes and checks the execution profile that scripts/build-linux.sh optimises the level 3 game module with.
# Usage:
#   scripts/module-profile.sh make    builds an instrumented module, runs the training script with it and records the
#                                     profile; needs a finished scripts/build-linux.sh and changes no built module
#   scripts/module-profile.sh flags   prints the compiler flags that use the recorded profile; prints the reason
#                                     instead and returns 1 when there is no profile or it does not match
# The profile comes from the game: it lives in private/pgo/<disc ID>/ and is never committed.
# A profile matches when the game executable, the recompiler and its settings, the compiler and MARCH are the ones it was
# made with. Runtime functions changed since then are built without it, with a compiler warning.
# A failed make keeps build/.../modules-profile, so the next one does not build the instrumented module again.
# Environment:
#   MARCH=native        CPU target for the game module, as in scripts/build-linux.sh
#   TRAIN=...           training script (default private/pgo/train.sh), run from the repository with MODULE set to the
#                       instrumented module; it must return 0. A killed runner leaves no profile, and one stopped by
#                       --retraces or --limit exits with 1
#   OUT=...             build directory (default build/linux-<arch>)
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
OUT=${OUT:-build/linux-$(uname -m)}
MARCH=${MARCH:-native}
TRAIN=${TRAIN:-private/pgo/train.sh}
PORT=$OUT/lib/ModernGekko/moderngekko-port
DISC_ID=$(sed -n 's/^GAME_DISC_ID:[A-Z]*=//p' "$OUT/CMakeCache.txt" 2>/dev/null || true)
[ -n "$DISC_ID" ] || { echo "no configured build in $OUT (run scripts/build-linux.sh)"; exit 1; }
GAME=private/extracted/$DISC_ID
STORE=private/pgo/$DISC_ID

# sha256 FILE: prints the file's SHA-256, or nothing when it cannot be read.
sha256() {
  sha256sum "$1" 2>/dev/null | cut -d' ' -f1
}

# identity: prints what a profile depends on, one name=value line each.
identity() {
  echo "game=$(sha256 "$GAME/sys/main.dol")"
  echo "recompiler=$(sha256 "$OUT/lib/ModernGekko/dolrecomp")"
  echo "compiler=$(clang --version 2>/dev/null | head -n 1)"
  echo "march=$MARCH"
  echo "settings=$(scripts/module-build.sh settings)"
}

# print_flags: prints the flags for the recorded profile, or the reason and returns 1.
print_flags() {
  if [ ! -f "$STORE/profile.txt" ]; then
    echo "no profile in $STORE (scripts/module-profile.sh make creates one)"
    return 1
  fi
  hash=$(sed -n 's/^profile=//p' "$STORE/profile.txt")
  changed=$(identity | while IFS= read -r line; do
    grep -qxF -- "$line" "$STORE/profile.txt" || printf ' %s' "${line%%=*}"
  done)
  if [ -n "$changed" ]; then
    echo "the profile in $STORE does not match; changed since it was made:$changed"
    return 1
  fi
  if [ -z "$hash" ] || [ "$(sha256 "$STORE/$hash.profdata")" != "$hash" ]; then
    echo "the profile in $STORE is missing or damaged"
    return 1
  fi
  echo "-fprofile-use=$ROOT/$STORE/$hash.profdata -Wno-profile-instr-unprofiled"
}

# make_profile: builds the instrumented module, trains it and records the merged profile.
make_profile() {
  [ -x "$PORT" ] || { echo "error: no $PORT (run scripts/build-linux.sh)" >&2; exit 1; }
  [ -f "$TRAIN" ] || { echo "error: no training script $TRAIN (see docs/building.md)" >&2; exit 1; }
  profdata=$(clang --print-prog-name=llvm-profdata)
  "$profdata" --version >/dev/null || { echo "error: llvm-profdata does not run" >&2; exit 1; }

  work=$OUT/modules-profile
  scripts/module-build.sh build "$PORT" "$GAME" 3 "$work" clang "$MARCH" \
    "-fprofile-generate -mllvm -vp-counters-per-site=8"

  raw=$work/raw
  rm -rf "$raw"
  mkdir -p "$raw" "$STORE"
  raw=$(realpath "$raw")
  module=$(cat "$work/$DISC_ID/active-module.txt")
  MODULE=$(realpath "$module") LLVM_PROFILE_FILE="$raw/%p.profraw" sh "$TRAIN" ||
    { echo "error: the training script $TRAIN failed; no profile recorded" >&2; exit 1; }
  set -- "$raw"/*.profraw
  [ -s "$1" ] || { echo "error: the training runs left no profile in $raw" >&2; exit 1; }

  "$profdata" merge -o "$work/merged.profdata" "$@"
  hash=$(sha256 "$work/merged.profdata")
  mv "$work/merged.profdata" "$STORE/$hash.profdata"
  { identity; echo "profile=$hash"; } >"$STORE/profile.txt.new"
  mv "$STORE/profile.txt.new" "$STORE/profile.txt"
  for old in "$STORE"/*.profdata; do
    [ "$old" = "$STORE/$hash.profdata" ] || rm -f "$old"
  done
  rm -rf "$work"
  echo "profile of $# training runs recorded in $STORE; scripts/build-linux.sh uses it from now on"
}

case "$1" in
  make) make_profile ;;
  flags) print_flags ;;
  *) echo "usage: scripts/module-profile.sh make|flags" >&2; exit 2 ;;
esac
