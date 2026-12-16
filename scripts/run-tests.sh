#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs every unit test and the legal-check self-test. Needs a build directory from scripts/build-linux.sh.
# The tests get an empty NAND and data directory under private/, removed afterwards.
# Environment: BUILD (default build/linux-<arch>).
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
BUILD=${BUILD:-build/linux-$(uname -m)}
[ -f "$BUILD/CMakeCache.txt" ] || { echo "error: no build directory at $BUILD (run scripts/build-linux.sh)" >&2; exit 1; }
cmake --build "$BUILD" --target thawmere-tests
mkdir -p private
SCRATCH=$(mktemp -d "$ROOT/private/test-run.XXXXXX")
trap 'rm -rf "$SCRATCH"' EXIT
mkdir "$SCRATCH/nand" "$SCRATCH/data"
status=0
env SDL_AUDIO_DRIVER=dummy THAWMERE_NAND="$SCRATCH/nand" XDG_DATA_HOME="$SCRATCH/data" \
  ctest --test-dir "$BUILD/native" -L thawmere --output-on-failure || status=1
tests/legal-check/selftest.sh || status=1
exit $status
