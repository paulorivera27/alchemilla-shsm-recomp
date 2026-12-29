#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Points this clone at .githooks/ so every commit and push runs scripts/legal-check.sh, and gives a clone that has
# no list of approved files the one in .github/legal-approved.txt.
set -e
cd "$(git rev-parse --show-toplevel)"
git config core.hooksPath .githooks
approvals=$(git rev-parse --git-dir)/legal-approved.txt
[ -e "$approvals" ] || cp .github/legal-approved.txt "$approvals"
echo "core.hooksPath = $(git config core.hooksPath)"
