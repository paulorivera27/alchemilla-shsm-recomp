#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Installs what a build and the tests need on Ubuntu 26.04 (.github/workflows/checks.yml). Run as root.
set -e
export DEBIAN_FRONTEND=noninteractive
apt-get update
apt-get install -y --no-install-recommends \
  ca-certificates clang cmake curl git libclang-rt-dev lld ninja-build pkg-config python3 \
  libabsl-dev libfreetype-dev libgtest-dev libpng-dev libsdl3-dev libsqlite3-dev libxxhash-dev libzstd-dev zlib1g-dev
