#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds and runs every unit test, Aurora's GX FIFO, texture, cache, recording, readback, present target, render worker
# and file tests and the legal-check self-test. Needs a build directory from scripts/build-linux.sh.
# The tests get an empty NAND, data and temporary directory under private/, removed afterwards.
# Environment: BUILD (default build/linux-<arch>).
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
BUILD=${BUILD:-build/linux-$(uname -m)}
[ -f "$BUILD/CMakeCache.txt" ] || { echo "error: no build directory at $BUILD (run scripts/build-linux.sh)" >&2; exit 1; }
cmake --build "$BUILD" --target alchemilla-tests gx_fifo_tests gx_texture_cache_tests texture_replacement_streaming_tests \
  lru_cache_tests gfx_recording_tests gfx_readback_tests present_target_tests render_worker_tests io_tests
mkdir -p private
SCRATCH=$(mktemp -d "$ROOT/private/test-run.XXXXXX")
trap 'rm -rf "$SCRATCH"' EXIT
mkdir "$SCRATCH/nand" "$SCRATCH/data"
status=0
env SDL_AUDIO_DRIVER=dummy ALCHEMILLA_NAND="$SCRATCH/nand" XDG_DATA_HOME="$SCRATCH/data" \
  ctest --test-dir "$BUILD" -L alchemilla --no-tests=error --output-on-failure || status=1
for t in gx_fifo_tests gx_texture_cache_tests texture_replacement_streaming_tests lru_cache_tests gfx_recording_tests \
  gfx_readback_tests present_target_tests render_worker_tests io_tests; do
  env -u AURORA_SYNC_TEXTURE_LOADS TMPDIR="$SCRATCH" "$BUILD/native/aurora/tests/$t" --gtest_brief=1 || status=1
done
tests/legal-check/selftest.sh || status=1
exit $status
