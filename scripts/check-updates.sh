#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Lists the submodules in extern/ that have newer versions, and how many of this project's patches still fit them.
# Changes nothing: not the submodules, their checkouts or the versions the build uses. See docs/updating.md.
# Usage: scripts/check-updates.sh [SUBMODULE...]     such as extern/aurora; without a name it looks at all of them
# The newest version is the end of the branch .gitmodules names. Its files are downloaded to a temporary folder.
# Exit status: 0 when everything is current, 1 when something is newer, 2 when a version could not be read.
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT" || exit 2
TMP=$(mktemp -d) || exit 2
trap 'rm -rf "$TMP"' EXIT
status=0

# setting PATH NAME: prints a setting of a submodule.
setting() {
  git config -f .gitmodules --get "submodule.$1.$2"
}

# patch_folder PATH: prints the folder in patches/ for a submodule.
patch_folder() {
  basename "$1" | tr '[:upper:]' '[:lower:]'
}

# fitting REPO FOLDER: prints how many patches of patches/FOLDER apply to FETCH_HEAD in order, and names the others.
fitting() {
  GIT_INDEX_FILE="$TMP/index" git -C "$1" read-tree FETCH_HEAD || return 1
  total=0
  others=
  for patch in "$ROOT/patches/$2"/*.patch; do
    [ -f "$patch" ] || continue
    total=$((total + 1))
    GIT_INDEX_FILE="$TMP/index" git -C "$1" apply --cached "$patch" 2>/dev/null || others="$others
    $(basename "$patch")"
  done
  missing=$(printf '%s' "$others" | grep -c .)
  echo "  patches that fit as they are: $((total - missing)) of $total"
  [ -z "$others" ] || echo "  to adapt (a patch can also fail because one before it did):$others"
}

# check PATH: reports one submodule.
check() {
  url=$(setting "$1" url) && branch=$(setting "$1" branch) || { echo "$1: no url or branch in .gitmodules" >&2; return 2; }
  pinned=$(git rev-parse --verify --quiet ":$1") || { echo "$1: not a submodule" >&2; return 2; }
  newest=$(git ls-remote --exit-code "$url" "refs/heads/$branch" | cut -f1)
  [ -n "$newest" ] || { echo "$1: cannot read $branch of $url" >&2; return 2; }
  if [ "$pinned" = "$newest" ]; then
    echo "$1: current ($(echo "$pinned" | cut -c1-7))"
    return 0
  fi
  echo "$1: $(echo "$pinned" | cut -c1-7) is used, $branch is at $(echo "$newest" | cut -c1-7)"
  echo "  changes: ${url%.git}/compare/$pinned...$newest"
  repo=$TMP/$(patch_folder "$1")
  git init -q "$repo" && git -C "$repo" fetch -q --depth 1 "$url" "$newest" ||
    { echo "$1: cannot download $newest" >&2; return 2; }
  fitting "$repo" "$(patch_folder "$1")" || return 2
  return 1
}

[ $# -gt 0 ] || set -- $(git config -f .gitmodules --get-regexp '^submodule\..*\.path$' | cut -d' ' -f2)
for path in "$@"; do
  check "${path%/}"
  result=$?
  [ "$result" -le "$status" ] || status=$result
done
exit $status
