#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# usage: tools/re/make_patch.sh patches/FOLDER/NNNN-name.patch FILE...  (FILE relative to the folder's source tree)
# Writes the patch as the difference between FILE with every other patch of the folder applied and FILE as it is now;
# FILE may be new. Works in a scratch index: neither the checkout nor its index changes.
# The other patches must apply without this one, so a patch that later ones build on cannot be rewritten this way.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
FOLDER=$(basename "$(dirname "$1")")
case "$FOLDER" in
  aurora) REPO=$ROOT/extern/aurora ;;
  moderngekko) REPO=$ROOT/lib/ModernGekko ;;
  recompcore) REPO=$ROOT/lib/ModernGekko/vendor/dolphin ;;
  dolrecomp) REPO=$ROOT/lib/ModernGekko/vendor/dolphin/DolRecomp ;;
  *) echo "no source tree for patches/$FOLDER" >&2; exit 1 ;;
esac
OUT=$ROOT/patches/$FOLDER/$(basename "$1"); shift
[ $# -gt 0 ] || { echo "name the files of the patch" >&2; exit 1; }
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
export GIT_INDEX_FILE="$TMP/index"
cd "$REPO"
git read-tree HEAD
for p in "$ROOT/patches/$FOLDER"/*.patch; do
  [ "$p" = "$OUT" ] || git apply --cached "$p"
done
BASE=$(git write-tree)
git add -A -- "$@"
git diff --cached --src-prefix=a/ --dst-prefix=b/ "$BASE" -- "$@" > "$TMP/patch"
[ -s "$TMP/patch" ] || { echo "no difference: $OUT not written" >&2; exit 1; }
cp "$TMP/patch" "$OUT"
echo "wrote $OUT"
