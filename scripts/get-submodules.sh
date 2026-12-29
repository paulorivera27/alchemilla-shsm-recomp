#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Downloads the third-party code the build needs: the submodules in extern/, and the one DolRecomp brings itself.
# The submodules of RecompCore are left out: they are large and nothing here uses them.
# Run it again after a pull that moved a submodule: the changes in that submodule, normally the patches the next build
# applies again, are first set aside with git stash.
# It checks out the commits this repository names. A submodule moved by hand goes back, unless the move is staged
# (git add extern/NAME); the script prints the commit it leaves.
set -e
cd "$(dirname "$0")/.."

# set_aside FOLDER: prints the move of a downloaded submodule that is not at the commit this repository names, and
# stashes its changes. Stops the script when the repository names no single commit, as in a merge conflict.
set_aside() {
  [ -e "$1/.git" ] || return 0
  want=$(git rev-parse --verify --quiet ":$1") ||
    { echo "$1: no single version in the index (a merge conflict?)" >&2; exit 1; }
  have=$(git -C "$1" rev-parse HEAD)
  [ "$have" != "$want" ] || return 0
  echo "$1 moves from $have to $want"
  [ -n "$(git -C "$1" status --porcelain --ignore-submodules=all)" ] || return 0
  echo "  its changes are kept in its git stash"
  git -C "$1" stash push --quiet --include-untracked
}

for path in $(git config -f .gitmodules --get-regexp '^submodule\..*\.path$' | cut -d' ' -f2); do
  set_aside "$path"
done
git submodule update --init --depth 1
git -C extern/DolRecomp submodule update --init --depth 1
