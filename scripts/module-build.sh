#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds one recompiled game module; the settings shared by scripts/build-linux.sh and scripts/module-profile.sh.
# Usage:
#   scripts/module-build.sh build PORT GAME LEVEL OUTPUT TOOLCHAIN MARCH [FLAGS]
#                                     runs the port tool PORT on the extracted game with extra compiler flags; the module
#                                     always carries line tables (clang -gline-tables-only, gcc -g1), so profiles map its
#                                     code to the generated source lines
#   scripts/module-build.sh settings  prints the recompiler settings
set -e
SETTINGS="DOLRECOMP_CALLSITE_HOOKS=1 DOLRECOMP_UNSAFE_DIRECT_CALLS=1"
case "$1" in
  settings) echo "$SETTINGS" ;;
  build)
    LINE_TABLES=-gline-tables-only
    [ "$6" = gcc ] && LINE_TABLES=-g1
    exec env $SETTINGS CFLAGS="-march=$7 $LINE_TABLES${8:+ $8}" \
      "$2" build "$3" --backend c --toolchain "$6" --opt-level "$4" --output "$5"
    ;;
  *) echo "usage: scripts/module-build.sh build PORT GAME LEVEL OUTPUT TOOLCHAIN MARCH [FLAGS] | settings" >&2; exit 2 ;;
esac
