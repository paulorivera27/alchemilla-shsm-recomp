#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# usage: tools/re/make_patch.sh patches/recompcore/NNNN-name.patch FILE...  (FILE relative to vendor/dolphin)
# Writes the patch as the difference between FILE with every other recompcore patch applied and FILE as it is now.
# Stages the base in the submodule index only to diff against it and resets the index afterwards; nothing is
# committed.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
REPO=$ROOT/lib/ModernGekko/vendor/dolphin
OUT=$ROOT/$1; shift
TMP=$(mktemp -d)
cd "$REPO"
git diff --cached --quiet || { echo "submodule index not clean" >&2; exit 1; }
for f in "$@"; do mkdir -p "$TMP/$(dirname "$f")"; cp "$f" "$TMP/$f"; git checkout -- "$f"; done
for p in "$ROOT"/patches/recompcore/*.patch; do
  [ "$p" = "$OUT" ] && continue
  for f in "$@"; do
    if grep -q "^+++ b/$f\$" "$p"; then git apply --include="$f" "$p"; fi
  done
done
git add -- "$@"
for f in "$@"; do cp "$TMP/$f" "$f"; done
git diff --src-prefix=a/ --dst-prefix=b/ -- "$@" > "$OUT"
git reset -q -- "$@"
rm -rf "$TMP"
for p in "$ROOT"/patches/recompcore/*.patch; do git apply --reverse --check "$p" || echo "does not reverse-check: $p" >&2; done
echo "wrote $OUT"
