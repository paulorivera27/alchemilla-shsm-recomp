#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Compares the tables alchemilla-module-tables writes for made-up input with those of RecompCore's own script.
# Usage: module_tables_test.sh PROGRAM
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
D=$(mktemp -d)
trap 'rm -r "${D:?}"' EXIT
cat >"$D/generated.h" <<'H'
if (address >= 0x00001000u && address < 0x00001020u) {}
u32 offset = address - 0x00002000u;
  if (offset < 0x20u) {}
void func_00001000(CPUState* ctx);
void func_00001010(CPUState* ctx);
void func_00002000(CPUState* ctx);
H
printf '0x00001004-0x00001008\nnothing\n0x00001000-0x00001000\n' >"$D/smc.txt"
python3 -I - "$D/main.dol" <<'P'
import struct, sys
head = bytearray(0x100)
for i, (offset, address, size) in enumerate([(0x100, 0x00001000, 0x20), (0x120, 0x00002000, 0x20)]):
    struct.pack_into(">I", head, i * 4, offset)
    struct.pack_into(">I", head, 0x48 + i * 4, address)
    struct.pack_into(">I", head, 0x90 + i * 4, size)
open(sys.argv[1], "wb").write(bytes(head) + bytes(range(64)))
P
plain() {
  sed -e '/^\/\//d' -e 's# */\*.*\*/##' "$1"
}
python3 -I "$ROOT/extern/RecompCore/module-template/gen_module_tables.py" \
  "$D/generated.h" "$D/smc.txt" "$D/main.dol" "$D/a" >/dev/null
"$1" "$D/generated.h" "$D/smc.txt" "$D/main.dol" "$D/b"
plain "$D/a" >"$D/a.plain"
plain "$D/b" >"$D/b.plain"
cmp "$D/a.plain" "$D/b.plain"
: >"$D/smc.txt"
"$1" "$D/generated.h" "$D/smc.txt" "$D/main.dol" "$D/b"
grep -q 'MODULE_SMC_RANGE_COUNT 0u' "$D/b"
echo 'void func_00003000(CPUState* ctx);' >>"$D/generated.h"
if "$1" "$D/generated.h" "$D/smc.txt" "$D/main.dol" "$D/b" 2>/dev/null; then
  echo "a function outside all ranges was accepted" >&2
  exit 1
fi
echo "the tables are equal"
