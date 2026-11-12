#!/bin/sh
# Points this clone at .githooks/ so every commit and push runs scripts/legal-check.sh.
set -e
cd "$(git rev-parse --show-toplevel)"
git config core.hooksPath .githooks
echo "core.hooksPath = $(git config core.hooksPath)"
