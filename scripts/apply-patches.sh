#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Applies this project's changes to the submodules in extern/ to the local checkout: RecompCore
# (patches/recompcore/), DolRecomp (patches/dolrecomp/) and Aurora (patches/aurora/).
# Safe to re-run: the files a series touches are compared with HEAD plus each leading part of the series (built in a
# scratch index), and only the patches after the longest matching part are applied. Files that match no part of the
# series stop the build with their names.
# The source archive of a release, which has the file version, contains the patched code already.
# Nothing here is committed to the submodules; .gitmodules sets ignore = dirty so git status stays clean.
# Drop a patch once the fix is merged upstream and the submodule is bumped past it.
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
[ ! -f "$ROOT/version" ] || exit 0

# series_matches repo count files patch...: true when the files equal HEAD with the first count patches applied.
series_matches() {
  m_repo=$1
  m_count=$2
  m_files=$3
  shift 3
  m_tmp=$(mktemp -d)
  m_index="$m_tmp/index"
  GIT_INDEX_FILE=$m_index git -C "$m_repo" read-tree HEAD
  m_done=0
  for m_patch in "$@"; do
    [ "$m_done" -lt "$m_count" ] || break
    if ! GIT_INDEX_FILE=$m_index git -C "$m_repo" apply --cached "$m_patch" 2>/dev/null; then
      rm -rf "$m_tmp"
      return 1
    fi
    m_done=$((m_done + 1))
  done
  for m_file in $m_files; do
    m_want=$(GIT_INDEX_FILE=$m_index git -C "$m_repo" ls-files -s -- "$m_file" | cut -d' ' -f2)
    m_have=
    if [ -f "$m_repo/$m_file" ]; then
      m_have=$(git -C "$m_repo" hash-object -- "$m_file")
    fi
    if [ "$m_want" != "$m_have" ]; then
      rm -rf "$m_tmp"
      return 1
    fi
  done
  rm -rf "$m_tmp"
  return 0
}

# need_submodule FOLDER: stops the script when the submodule in FOLDER is not downloaded.
need_submodule() {
  [ -e "$1/.git" ] || { echo "$1 is not downloaded yet; run: scripts/get-submodules.sh" >&2; exit 1; }
}

apply_set() {
  repo="$1"
  dir="$2"
  set -- "$ROOT"/patches/"$dir"/*.patch
  [ -f "$1" ] || return 0
  need_submodule "$repo"
  total=$#
  for patch in "$@"; do
    if ! grep -q -e '^--- a/' -e '^+++ b/' "$patch" ||
       grep -e '^diff --git ' "$patch" | grep -qv '^diff --git a/.* b/'; then
      echo "patches/$dir/$(basename "$patch"): paths must start with a/ and b/ (see tools/re/make_patch.sh)" >&2
      exit 1
    fi
  done
  files=$(sed -n -e 's|^+++ b/||p' -e 's|^--- a/||p' "$@" | sort -u)
  done_count=-1
  for count in "$total" 0 $(seq $((total - 1)) -1 1); do
    if series_matches "$repo" "$count" "$files" "$@"; then
      done_count=$count
      break
    fi
  done
  if [ "$done_count" -lt 0 ]; then
    echo "patches/$dir: the files the series touches match neither HEAD nor HEAD with a leading part of it:" >&2
    echo "$files" | sed 's/^/  /' >&2
    echo "After a pull that moved the submodule, run scripts/get-submodules.sh; otherwise restore them" >&2
    echo "(git -C $repo checkout -- <files>) and run again." >&2
    exit 1
  fi
  shift "$done_count"
  for patch in "$@"; do
    git -C "$repo" apply "$patch"
    echo "applied patches/$dir/$(basename "$patch")"
  done
}

apply_set "$ROOT/extern/RecompCore" recompcore
apply_set "$ROOT/extern/DolRecomp" dolrecomp
need_submodule "$ROOT/extern/DolRecomp/extern/tomlc17"
if [ "$(git -C "$ROOT/extern/DolRecomp/extern/tomlc17" rev-parse HEAD)" != \
     "$(git -C "$ROOT/extern/DolRecomp" rev-parse HEAD:extern/tomlc17)" ]; then
  echo "extern/DolRecomp/extern/tomlc17 is not the version DolRecomp names; run:" >&2
  echo "git -C extern/DolRecomp submodule update --init --depth 1" >&2
  exit 1
fi
apply_set "$ROOT/extern/aurora" aurora
