#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# usage: tools/re/make_patch.sh [--earlier] patches/FOLDER/NNNN-name.patch FILE...  (FILE relative to the folder's source tree)
# Writes the patch as the difference between FILE with every other patch of the folder applied and FILE as it is now;
# FILE may be new. Works in a scratch index: neither the checkout nor its index changes.
# The other patches must apply without this one, so a patch that later ones build on cannot be rewritten this way.
# --earlier: takes only the patches before this one, for a checkout that has no later ones applied.
set -e
EARLIER=
[ "$1" != --earlier ] || { EARLIER=1; shift; }
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
FOLDER=$(basename "$(dirname "$1")")
case "$FOLDER" in
  aurora) REPO=$ROOT/extern/aurora ;;
  recompcore) REPO=$ROOT/extern/RecompCore ;;
  dolrecomp) REPO=$ROOT/extern/DolRecomp ;;
  *) echo "no source tree for patches/$FOLDER" >&2; exit 1 ;;
esac
OUT=$ROOT/patches/$FOLDER/$(basename "$1"); shift
[ -z "$EARLIER" ] || [ -f "$OUT" ] || { echo "--earlier rewrites an existing patch: $OUT" >&2; exit 1; }
[ $# -gt 0 ] || { echo "name the files of the patch" >&2; exit 1; }
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
export GIT_INDEX_FILE="$TMP/index"
cd "$REPO"
git read-tree HEAD
for p in "$ROOT/patches/$FOLDER"/*.patch; do
  if [ "$p" = "$OUT" ]; then
    [ -z "$EARLIER" ] || break
    continue
  fi
  git apply --cached "$p"
done
BASE=$(git write-tree)
git add -A -- "$@"
git diff --cached --src-prefix=a/ --dst-prefix=b/ "$BASE" -- "$@" > "$TMP/patch"
[ -s "$TMP/patch" ] || { echo "no difference: $OUT not written" >&2; exit 1; }
cp "$TMP/patch" "$OUT"
echo "wrote $OUT"
