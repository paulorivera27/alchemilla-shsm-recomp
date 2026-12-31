#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds scratch repositories and checks that scripts/legal-check.sh rejects each forbidden case and accepts the
# allowed ones, in --staged, --all, --history and --message modes. Restricted names are assembled at run time. Usage: tests/legal-check/selftest.sh
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
CHECK=$HERE/../../scripts/legal-check.sh
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
pass=0
bad=0
n=0
K=Kon; K="${K}ami"
SH=Silent; SH="$SH Hill"
SM=Shattered; SM="$SM Memories"
H=hill_

fresh() {
    n=$((n + 1))
    R=$T/r$n
    mkdir -p "$R" && cd "$R" && git init -q . && git config user.email t@t && git config user.name t
}

verdict() {
    local mode=$1 want=$2 name=$3 got
    if bash "$CHECK" $mode >/dev/null 2>&1; then got=pass; else got=fail; fi
    if [ "$got" = "$want" ]; then pass=$((pass + 1)); else bad=$((bad + 1)); echo "WRONG: $name [$mode] (wanted $want, got $got)"; fi
}

staged() {
    verdict --staged "$1" "$2"
    git rm -q -r --cached . >/dev/null 2>&1
}

add() { git add -f -- "$1" >/dev/null; }

fresh
mkdir -p src notes
printf 'int main(void){return 0;}\n' >src/ok.c; add src/ok.c; staged pass "plain source"
printf 'Needs your own copy of %s: %s.\n' "$SH" "$SM" >README.md; add README.md; staged pass "name in README"
printf '%s notes\n' "$K" >notes/n.md; add notes/n.md; staged fail "name in non-README content"
printf '// Nintendo SDK\n' >src/n.c; add src/n.c; staged pass "Nintendo in content is allowed"
printf 'x' >src/Nintendo.c; add src/Nintendo.c; staged fail "Nintendo in a path"
printf 'x' >"src/silent_${H}main.c"; add "src/silent_${H}main.c"; staged fail "restricted name in a path"
printf 'x' >CLAUDE.md; add CLAUDE.md; staged fail "CLAUDE.md force-added"
mkdir -p .claude; printf '{}' >.claude/settings.json; add .claude/settings.json; staged fail ".claude force-added"
mkdir -p private; printf 'notes' >private/n.txt; add private/n.txt; staged fail "private/ force-added"
printf 'x' >keys.txt; add keys.txt; staged fail "keys.txt"
printf 'MZ' >a.dol; add a.dol; staged fail ".dol extension"
printf 'MZ' >GAME.DOL; add GAME.DOL; staged fail "uppercase .DOL"
printf 'x' >m.profdata; add m.profdata; staged fail ".profdata extension"
printf 'x' >m.profraw; add m.profraw; staged fail ".profraw extension"
: >empty.iso; add empty.iso; staged fail "empty .iso"
python3 -I -c "open('big2.txt','w').write('a\n'*300000)"; add big2.txt; staged fail "text over size limit"
{ head -c 2000 /dev/urandom; printf '\0'; } >data.txt; add data.txt; staged fail "binary with .txt name"
python3 -I -c "open('mixed.txt','wb').write(b'a\n'*180000 + bytes(range(256))*200)"; add mixed.txt; staged fail "text followed by binary"
python3 -I -c "
d=bytearray(64); d[24:28]=bytes.fromhex('5d1c9ea3'); open('disc.txt','wb').write(bytes(d))"; add disc.txt; staged fail "Wii disc magic"
printf 'a\377\376b\n' >nonul.txt; add nonul.txt; staged fail "binary without a NUL byte"
printf 'caf\351\n' >latin1.txt; add latin1.txt; staged fail "text in another encoding"
printf 'caf\303\251 \342\202\254\n' >utf8.txt; add utf8.txt; staged pass "UTF-8 text beyond ASCII"
sha=$(sha256sum nonul.txt | cut -d' ' -f1); printf '%s  nonul.txt  2026-01-01  t\n' "$sha" >.git/legal-approved.txt; add nonul.txt; staged pass "approved binary without a NUL byte"; rm -f .git/legal-approved.txt
printf '\177ELF....' >prog.txt; add prog.txt; staged fail "ELF magic"
printf 'THWSTATE....' >slot.txt; add slot.txt; staged fail "save state magic"
printf 'x' >slot.state; add slot.state; staged fail "save state extension"
printf '\177ELF....' >'0:x.dol'; add '0:x.dol'; staged fail "path that looks like a stage reference"
for i in 1 2 3 4 5 6 7 8; do echo "x = 0x80${i}00000;"; done >src/addr.c; add src/addr.c; staged fail "address dump"
python3 -I -c "print(' '.join('0x80%06x' % i for i in range(100)))" >src/oneline.c; add src/oneline.c; staged fail "addresses on one line"
for i in 1 2 3 4 5 6 7 8 9; do echo "  lwz r3, 0(r4)"; done >src/dis.txt; add src/dis.txt; staged fail "disassembly"
for i in 1 2 3 4 5; do echo "  0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10,"; done >src/bytes.c; add src/bytes.c; staged fail "byte dump"
printf '// %s helper\n' "$K" >src/name.c; add src/name.c; staged fail "restricted name in source"
printf 'common ke%s 0123456789abcdef0123456789abcdef\n' y >src/k.txt; add src/k.txt; staged fail "key material"
mkdir -p tests/legal-check; for i in 1 2 3 4 5 6 7 8 9; do echo "  lwz r3, 0(r4)"; done >tests/legal-check/other.sh; add tests/legal-check/other.sh; staged fail "other file in the tests dir is not exempt"
printf 'PNGDATA\0\0' >fig.png; add fig.png; staged fail "png without approval"
sha=$(sha256sum fig.png | cut -d' ' -f1)
printf '%s  fig.png  2026-01-01  test\n' "$sha" >.git/legal-approved.txt; add fig.png; staged pass "png with matching approval"
printf 'changed\0' >fig.png; add fig.png; staged fail "approved file edited afterwards"
{ head -c 3000 /dev/urandom; printf '\0'; } >'dump|'; add 'dump|'; staged fail "binary named with a regex metacharacter"
printf 'other\0' >'x|fig.png'; add 'x|fig.png'; staged fail "approval regex bypass"

printf 'MZ' >a.dol; sha=$(sha256sum a.dol | cut -d' ' -f1); printf '%s  a.dol  2026-01-01  t\n' "$sha" >.git/legal-approved.txt; add a.dol; staged fail "approval cannot override a never-extension"
for i in 1 2 3 4 5 6 7 8 9; do echo "  lwz r3, 0(r4)"; done >src/dis2.txt; sha=$(sha256sum src/dis2.txt | cut -d' ' -f1); printf '%s  src/dis2.txt  2026-01-01  t\n' "$sha" >.git/legal-approved.txt; add src/dis2.txt; staged fail "approval cannot override disassembly"
printf 'common ke%s 0123456789abcdef0123456789abcdef\n' y >src/k2.txt; sha=$(sha256sum src/k2.txt | cut -d' ' -f1); printf '%s  src/k2.txt  2026-01-01  t\n' "$sha" >.git/legal-approved.txt; add src/k2.txt; staged fail "approval cannot override key material"
rm -f .git/legal-approved.txt
for i in 1 2 3 4 5 6 7 8; do echo "0X80${i}00000;"; done >src/upper.txt; add src/upper.txt; staged fail "uppercase 0X addresses"
for i in 1 2 3 4 5 6 7 8 9; do echo "8010${i}000 00000124 SomeFunction"; done >src/map.txt; add src/map.txt; staged fail "symbol map lines"
mkdir -p maps; echo 'offset = 4' >maps/a.layout; add maps/a.layout; staged fail "map file without an approval"
sha=$(sha256sum maps/a.layout | cut -d' ' -f1); printf '%s  maps/a.layout  2026-01-01  t\n' "$sha" >.git/legal-approved.txt; add maps/a.layout; staged pass "map file with matching approval"
rm -f .git/legal-approved.txt
for i in 1 2 3 4 5 6 7 8 9; do echo "80001234  7c0802a6  mflr r0"; done >src/dis3.txt; add src/dis3.txt; staged fail "disassembly with instruction words"
python3 -I -c "print('A' * 5000)" >src/long.txt; add src/long.txt; staged fail "very long line"
python3 -I -c "print('ab' * 100)" >src/hex.txt; add src/hex.txt; staged fail "long hex string"
printf 'Silent.%s\n' Hill >src/dot.c; add src/dot.c; staged fail "restricted name with a dot"
printf 'x' >wii_keys.txt; add wii_keys.txt; staged fail "keys.txt suffix"
printf 'version https://git-lfs.github.com/spec/v1\noid sha256:abc\nsize 5\n' >lfs.dat; add lfs.dat; staged fail "git lfs pointer"
printf 'int x;\n' >src/ok2.c; add src/ok2.c; : >.git/index.bak; cp .git/index .git/index.good; head -c 20 .git/index.good >.git/index
verdict --staged fail "corrupt index fails closed"
cp .git/index.good .git/index; git rm -r -q --cached . >/dev/null 2>&1
printf '%s fix\n' "$K" >msg.txt
verdict "--message msg.txt" fail "commit message with a restricted name"
printf 'Add parser\n' >msg.txt
verdict "--message msg.txt" pass "clean commit message"
printf 'Add readme\n\n# ------------------------ >8 ------------------------\n+%s in the diff\n' "$K" >msg.txt
verdict "--message msg.txt" pass "name below the scissors line is ignored"
mkdir -p a/private; printf 'n' >a/private/f; add a/private/f; staged fail "nested private/ directory"
{ for i in 1 2 3 4 5 6 7 8 9; do echo "  lwz r3, 0(r4)"; done; printf '\0'; } >src/dis4.bin2; sha=$(sha256sum src/dis4.bin2 | cut -d' ' -f1); printf '%s  src/dis4.bin2  2026-01-01  t\n' "$sha" >.git/legal-approved.txt; add src/dis4.bin2; staged fail "NUL byte does not make disassembly approvable"
{ printf 'common ke%s 0123456789abcdef0123456789abcdef\n' y; printf '\0'; } >src/k3.bin2; sha=$(sha256sum src/k3.bin2 | cut -d' ' -f1); printf '%s  src/k3.bin2  2026-01-01  t\n' "$sha" >.git/legal-approved.txt; add src/k3.bin2; staged fail "NUL byte does not make a key approvable"
printf 'PK\003\004zz' >pack.txt; add pack.txt; staged fail "zip magic"
printf 'PK' >x.zip; sha=$(sha256sum x.zip | cut -d' ' -f1); printf '%s  x.zip  2026-01-01  t\n' "$sha" >.git/legal-approved.txt; add x.zip; staged fail "approval cannot override an archive extension"
rm -f .git/legal-approved.txt

fresh
ln -s target link; git add link; git commit -qm link
rm link; { head -c 2000 /dev/urandom; printf '\0'; } >link; git add link
verdict --staged fail "symlink replaced by a binary file"

fresh
printf 'ok\n' >a.c; git add a.c; git commit -qm a
verdict --all pass "clean tree (--all)"
verdict --history pass "clean history"
mkdir -p private; printf 'n' >private/p.txt; git add -f private/p.txt; git commit -qm p
verdict --all fail "private/ tracked (--all)"
git rm -q private/p.txt; git commit -qm rm
verdict --all pass "private/ removed from the tree"
verdict --history fail "private/ file still in history"

fresh
{ head -c 2000 /dev/urandom; printf '\0'; } >blob; cp blob a.txt; mkdir -p private; cp blob private/p.txt; git add a.txt; git add -f private/p.txt; git commit -qm both
git rm -q -r private a.txt; git commit -qm rm
verdict --history fail "same blob under a clean path and private/"

fresh
python3 -I -c "
d=bytearray(64); d[24:28]=bytes.fromhex('5d1c9ea3'); open('disc.txt','wb').write(bytes(d))"
git add disc.txt; git commit -qm d --no-verify; git rm -q disc.txt; git commit -qm rm
verdict --history fail "disc magic blob in history"

fresh
printf '// %s\n' "$K" >n.c; git add n.c; git commit -qm n; git rm -q n.c; git commit -qm rm
verdict --history fail "restricted name in history content"

fresh
printf 'ok\n' >a.c; git add a.c; git commit -qm a
{ head -c 2000 /dev/urandom; printf '\0'; } >blob.txt; printf '\177ELF' | cat - blob.txt >elf.bin2
sha=$(git hash-object -w elf.bin2); git tag lite "$sha"
verdict --history fail "lightweight tag to an ELF blob"
git tag -d lite >/dev/null

fresh
printf 'ok\n' >a.c; git add a.c; git commit -qm a
mkdir -p private; printf 'n' >private/x; tree_inner=$(git hash-object -w private/x)
sub=$(printf '100644 blob %s\tx\n' "$tree_inner" | git mktree); top=$(printf '040000 tree %s\tprivate\n' "$sub" | git mktree)
git tag treetag "$top"
verdict --history fail "tag to a tree containing private/"
git tag -d treetag >/dev/null

fresh
printf 'ok\n' >a.c; git add a.c; git commit -qm "${K}-style fix"
verdict --history fail "restricted name in a commit message"

fresh
printf 'ok\n' >a.c; git add a.c; git commit -qm a
verdict --history pass "clean history before the broken ref"
printf '%s\n' 0123456789abcdef0123456789abcdef01234567 >.git/refs/heads/broken
verdict --history fail "a broken ref makes a clean history fail closed"
rm -f .git/refs/heads/broken

fresh
printf 'ok\n' >a.c; git add a.c; git commit -qm a
git tag -a v1 -m "$K release"
verdict --history fail "restricted name in an annotated tag message"

echo "selftest: $pass passed, $bad wrong"
[ "$bad" -eq 0 ]
