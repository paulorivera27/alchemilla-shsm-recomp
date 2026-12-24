#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds one recompiled game module; the settings shared by scripts/build-linux.sh and scripts/module-profile.sh.
# Usage:
#   scripts/module-build.sh build PORT GAME LEVEL OUTPUT TOOLCHAIN MARCH [FLAGS]
#                                     runs the port tool PORT on the extracted game with extra compiler flags; the module
#                                     always carries line tables (clang -gline-tables-only, gcc -g1), so profiles map its
#                                     code to the generated source lines, and a digest of the CPU target, so the port
#                                     tool rebuilds the module when MARCH=native means another CPU; LDFLAGS is not used
#   scripts/module-build.sh target TOOLCHAIN MARCH
#                                     prints that digest: of every macro the compiler predefines for MARCH
#   scripts/module-build.sh settings  prints the recompiler settings
set -e
SETTINGS="DOLRECOMP_CALLSITE_HOOKS=1 DOLRECOMP_UNSAFE_DIRECT_CALLS=1"

# target_digest TOOLCHAIN MARCH: prints 16 hexadecimal digits that change with the CPU features MARCH stands for.
target_digest() {
  macros=$("$1" "-march=$2" -dM -E -x c /dev/null) || return 1
  printf '%s\n' "$macros" | sha256sum | cut -c1-16
}

case "$1" in
  settings) echo "$SETTINGS" ;;
  target) target_digest "$2" "$3" ;;
  build)
    LINE_TABLES=-gline-tables-only
    [ "$6" = gcc ] && LINE_TABLES=-g1
    TARGET=$(target_digest "$6" "$7") || { echo "error: $6 cannot compile for -march=$7" >&2; exit 1; }
    exec env -u LDFLAGS $SETTINGS CFLAGS="-march=$7 -DMODULE_TARGET_$TARGET $LINE_TABLES${8:+ $8}" \
      "$2" build "$3" --backend c --toolchain "$6" --opt-level "$4" --output "$5"
    ;;
  *) echo "usage: scripts/module-build.sh build PORT GAME LEVEL OUTPUT TOOLCHAIN MARCH [FLAGS] | target TOOLCHAIN MARCH | settings" >&2; exit 2 ;;
esac
