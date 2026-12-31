#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Legal guard: refuses commits that would add game data, game-derived output, keys, local tool settings or
# restricted names.
#
# Usage: scripts/legal-check.sh [--staged | --all | --history | --message FILE]
#   --staged   (default) the blobs in the index, read by blob SHA; run by .githooks/pre-commit
#   --all      every tracked file as it is in the working tree
#   --history  every (path, blob) pair in every commit and ref, plus all commit messages; run by .githooks/pre-push
#   --message  a commit message file; run by .githooks/commit-msg
#
# Never overridable (hard): paths under private/, build/, modules/, dolrecomp-output/, local tool settings and key
# files; restricted names in a path; disc, executable, archive, build-artifact and save extensions; ELF, RVZ, WIA,
# WBFS, CISO, save state and Wii/GameCube disc magic; Git LFS pointers; PowerPC disassembly; key-looking strings.
# Approvable: media extensions, binary content (a NUL byte or invalid UTF-8), large text, very long lines,
# every file under maps/, game-address dumps, symbol-map lines, byte dumps, long hex strings and restricted names in
# content. A file passes these only when the local file $GIT_DIR/legal-approved.txt holds the line
# "<sha256>  <path>  <date>  <reason>" for the file's exact content and path, so any later edit needs a new review.
# .github/legal-approved.txt is the tracked copy of that list, for new clones and GitHub; docs/updating.md says how to add
# to it.
# A missing iconv, like any git failure, makes the check fail.
set -u

ROOT=$(git rev-parse --show-toplevel) || exit 2
cd "$ROOT" || exit 2
MODE=--staged
[ $# -gt 0 ] && MODE=$1

MAX_TEXT_BYTES=524288
MAX_LINE_CHARS=4000
HARD_PATH_RE='(^|/)(\.claude/|CLAUDE(\.local)?\.md$|\.mcp\.json$)|keys\.txt$|(^|/)(otp\.bin|seeprom\.bin)$|(^|/)(private|build|modules|dolrecomp-output)(/|$)|\.keys$'
NAME_PATH_RE='Silent[ _.-]?Hill|Shattered[ _.-]?Memories|Konami|Climax|Nintendo'
NAME_CONTENT_RE='Silent[ _.-]?Hill|Shattered[ _.-]?Memories|Konami|Climax'
NAME_CONTENT_OK='^README\.md$'
SELF_RE='^scripts/legal-check\.sh$'
HARD_EXT_RE='\.(dol|rel|elf|rvz|wia|iso|gcm|gcz|ciso|wbfs|wad|tik|tmd|cert|bin|arc|u8|szs|brres|tpl|thp|sav|state|dtm|raw|bnr|zip|7z|rar|tar|gz|xz|bz2|zst|so|a|o|dylib|dll|exe|profdata|profraw)$|\.nkit\.|\.s[0-9][0-9]$'
MEDIA_EXT_RE='\.(png|jpe?g|bmp|tga|dds|gif|webp|mp4|mkv|webm|wav|ogg|mp3|flac)$'
MNEMONICS='lwz|lwzu|lbz|lhz|stw|stwu|stb|sth|lfs|stfs|lfd|stfd|mflr|mtlr|mtctr|addi|addis|lis|li|ori|mr|cmpwi|cmplwi|rlwinm|bl|bne|beq|blt|bgt|ble|bge'
DISASM_RE="^[[:space:]]*([0-9A-Fa-f]{8}:?[[:space:]]+([0-9A-Fa-f]{8}[[:space:]]+)?)?(($MNEMONICS)[[:space:]]+(%?r[0-9]|%?f[0-9]|0x|-?[0-9])|blr|bctr|nop)"
APPROVED=$(git rev-parse --git-dir 2>/dev/null)/legal-approved.txt

fails=0
fail() {
    printf 'FAIL %s: %s\n' "$1" "$2" >&2
    fails=$((fails + 1))
}

approved() {
    [ -f "$APPROVED" ] || return 1
    awk -F'  ' -v s="$2" -v p="$1" '$1 == s && $2 == p { f = 1 } END { exit !f }' "$APPROVED"
}

magic_at() {
    od -An -tx1 -j "$2" -N "$3" "$1" 2>/dev/null | tr -d ' \n'
}

check_path() {
    local f=$1
    if printf '%s' "$f" | grep -q -i -E "$HARD_PATH_RE"; then
        fail "$f" "path is never committable (private data, build output, local tool settings or key file)"
        return 1
    fi
    if printf '%s' "$f" | grep -q -i -E "$NAME_PATH_RE"; then
        fail "$f" "restricted trademark/studio name in a path"
        return 1
    fi
    if printf '%s' "$f" | grep -q -i -E "$HARD_EXT_RE"; then
        fail "$f" "game-data, executable, archive or build-artifact extension (never committable)"
        return 1
    fi
    return 0
}

check_content() {
    local f=$1 tmp=$2 sha size m m0 nulfree
    [ -f "$tmp" ] || return
    m0=$(magic_at "$tmp" 0 4)
    case "$m0" in
        7f454c46) fail "$f" "ELF executable magic"; return ;;
        52565a01) fail "$f" "RVZ disc image magic"; return ;;
        57494101) fail "$f" "WIA disc image magic"; return ;;
        57424653) fail "$f" "WBFS disc image magic"; return ;;
        4349534f) fail "$f" "CISO disc image magic"; return ;;
        54485753) fail "$f" "save state magic (the console's memory)"; return ;;
        504b0304|377abcaf|55aa382d|59617a30) fail "$f" "archive magic (zip/7z/U8/Yaz0)"; return ;;
    esac
    [ "$(magic_at "$tmp" 24 4)" = 5d1c9ea3 ] && { fail "$f" "Wii disc header magic"; return; }
    [ "$(magic_at "$tmp" 28 4)" = c2339f3d ] && { fail "$f" "GameCube disc header magic"; return; }
    head -c 64 "$tmp" | grep -q -a '^version https://git-lfs' && { fail "$f" "Git LFS pointer (content would live outside git)"; return; }

    size=$(wc -c <"$tmp")
    [ "$size" -eq 0 ] && return
    nulfree=$(tr -d '\0' <"$tmp" | wc -c)
    m=$(grep -a -c -E "$DISASM_RE" "$tmp")
    [ "$m" -ge 8 ] && fail "$f" "$m lines look like PowerPC disassembly (never committable)"
    grep -a -q -i -E '(common|korean|vwii|ecc|ng|sd)[ _-]*key.{0,60}[0-9a-f]{32}' "$tmp" && fail "$f" "looks like an encryption key (never committable)"

    sha=$(sha256sum "$tmp" | cut -d' ' -f1)
    if ! approved "$f" "$sha"; then
        case "$f" in
            maps/*) fail "$f" "map file (approve in .git/legal-approved.txt after review)" ;;
        esac
        if printf '%s' "$f" | grep -q -i -E "$MEDIA_EXT_RE"; then
            fail "$f" "image/audio/video file (approve in .git/legal-approved.txt after review)"
        elif [ "$nulfree" -ne "$size" ]; then
            fail "$f" "binary file (approve in .git/legal-approved.txt after review)"
        elif ! iconv -f UTF-8 -t UTF-8 <"$tmp" >/dev/null 2>&1; then
            fail "$f" "not valid UTF-8 text, so binary or in another encoding (approve in .git/legal-approved.txt after review)"
        else
            [ "$size" -gt "$MAX_TEXT_BYTES" ] && fail "$f" "text file over $MAX_TEXT_BYTES bytes: generated or extracted output? (approve after review)"
            awk -v n="$MAX_LINE_CHARS" 'length($0) > n { f = 1 } END { exit !f }' "$tmp" && fail "$f" "line over $MAX_LINE_CHARS characters: encoded blob or dump? (approve after review)"
            if ! printf '%s' "$f" | grep -q -E "$SELF_RE"; then
                m=$(grep -o -i -E '0x[89][0-9a-f]{7}\b' "$tmp" | wc -l)
                [ "$m" -gt 5 ] && fail "$f" "$m game-memory addresses (0x8xxxxxxx/0x9xxxxxxx): keep addresses in maps/"
                m=$(grep -c -E '^[[:space:]]*(0x)?[89][0-9A-Fa-f]{7}[[:space:]]+(0x)?[0-9A-Fa-f]{1,8}[[:space:]]+[A-Za-z_]' "$tmp")
                [ "$m" -ge 8 ] && fail "$f" "$m lines look like a symbol map"
                m=$(grep -c -E '(0x[0-9A-Fa-f]{2}, ?){16,}|([0-9A-Fa-f]{2} ){24,}' "$tmp")
                [ "$m" -ge 4 ] && fail "$f" "$m lines look like raw byte dumps"
                grep -q -E '[0-9A-Fa-f]{129,}' "$tmp" && fail "$f" "long hex string"
            fi
        fi
    fi
    if ! printf '%s' "$f" | grep -q -E "$NAME_CONTENT_OK" && ! printf '%s' "$f" | grep -q -E "$SELF_RE" \
        && grep -q -a -i -E "$NAME_CONTENT_RE" "$tmp"; then
        approved "$f" "$sha" || fail "$f" "restricted trademark/studio name outside README.md"
    fi
}

check_entry() {
    local path=$1 mode=$2 tmp=$3
    check_path "$path" || return
    case "$mode" in
        160000|120000) return ;;
    esac
    check_content "$path" "$tmp"
}

tmp=$(mktemp)
list=$(mktemp)
refs=$(mktemp)
commits=$(mktemp)
trap 'rm -f "$tmp" "$list" "$refs" "$commits"' EXIT

gitfail() {
    fail "git" "$1 failed (failing closed)"
}

case "$MODE" in
    --staged)
        if ! git diff --cached --raw --no-abbrev --no-renames -z >"$list" 2>/dev/null; then
            gitfail "git diff --cached"
        else
            while IFS= read -r -d '' meta && IFS= read -r -d '' path; do
                set -- $meta
                newmode=$2 newsha=$4 status=$5
                case "$status" in D*) continue ;; esac
                if [ "$newmode" = 160000 ] || [ "$newmode" = 120000 ]; then
                    check_entry "$path" "$newmode" /dev/null
                    continue
                fi
                if ! git cat-file blob "$newsha" >"$tmp" 2>/dev/null; then
                    fail "$path" "cannot read the staged blob $newsha (failing closed)"
                    continue
                fi
                check_entry "$path" "$newmode" "$tmp"
            done <"$list"
        fi
        ;;
    --all)
        if ! git ls-files -z >"$list" 2>/dev/null; then
            gitfail "git ls-files"
        else
            while IFS= read -r -d '' path; do
                if [ -L "$path" ]; then
                    check_entry "$path" 120000 /dev/null
                elif [ -d "$path" ]; then
                    check_entry "$path" 160000 /dev/null
                elif [ -f "$path" ]; then
                    check_entry "$path" 100644 "$path"
                fi
            done <"$list"
        fi
        ;;
    --history)
        declare -A seen
        scan_tree() {
            local tree=$1 rec meta path mode sha key lst
            lst=$(mktemp)
            if ! git ls-tree -r -z --full-tree "$tree" >"$lst" 2>/dev/null; then
                gitfail "git ls-tree $tree"
                rm -f "$lst"
                return
            fi
            while IFS= read -r -d '' rec; do
                meta=${rec%%$'\t'*}
                path=${rec#*$'\t'}
                set -- $meta
                mode=$1 sha=$3
                key="$sha:$path"
                [ -n "${seen[$key]:-}" ] && continue
                seen[$key]=1
                if [ "$mode" = 160000 ] || [ "$mode" = 120000 ]; then
                    check_entry "$path" "$mode" /dev/null
                    continue
                fi
                if ! git cat-file blob "$sha" >"$tmp" 2>/dev/null; then
                    fail "$path" "cannot read history blob $sha (failing closed)"
                    continue
                fi
                check_entry "$path" "$mode" "$tmp"
            done <"$lst"
            rm -f "$lst"
        }
        git for-each-ref --format='%(objecttype) %(objectname) %(refname)' >"$refs" 2>/dev/null || gitfail "git for-each-ref"
        git rev-list --all >"$commits" 2>/dev/null || gitfail "git rev-list --all"
        while read -r commit; do
            [ -n "$commit" ] && scan_tree "$commit"
        done <"$commits"
        while read -r otype osha oref; do
            case "$otype" in
                commit) ;;
                tree) scan_tree "$osha" ;;
                blob)
                    if git cat-file blob "$osha" >"$tmp" 2>/dev/null; then check_content "ref $oref" "$tmp"; else gitfail "read blob ref $oref"; fi
                    ;;
                tag)
                    peeled=$(git rev-parse "$osha^{}" 2>/dev/null) || { gitfail "peel $oref"; continue; }
                    case "$(git cat-file -t "$peeled" 2>/dev/null)" in
                        tree) scan_tree "$peeled" ;;
                        blob) if git cat-file blob "$peeled" >"$tmp" 2>/dev/null; then check_content "ref $oref" "$tmp"; else gitfail "read tagged blob $oref"; fi ;;
                    esac
                    ;;
            esac
        done <"$refs"
        if git for-each-ref --format='%(contents)' refs/tags >"$tmp" 2>/dev/null; then
            grep -q -a -i -E "$NAME_CONTENT_RE" "$tmp" && fail "tag messages" "an annotated tag message contains a restricted trademark/studio name"
        else
            gitfail "git for-each-ref contents"
        fi
        if git rev-list --all --format=%B >"$tmp" 2>/dev/null; then
            grep -q -a -i -E "$NAME_CONTENT_RE" "$tmp" && fail "commit messages" "a commit message contains a restricted trademark/studio name"
        else
            gitfail "git rev-list --format"
        fi
        ;;
    --message)
        if [ $# -lt 2 ] || [ ! -f "$2" ]; then
            echo "usage: $0 --message FILE" >&2
            exit 2
        fi
        sed '/^# -\{24\} >8 -\{24\}$/,$d' "$2" | grep -v '^#' | grep -q -a -i -E "$NAME_CONTENT_RE" && fail "commit message" "contains a restricted trademark/studio name"
        ;;
    *)
        echo "usage: $0 [--staged | --all | --history | --message FILE]" >&2
        exit 2
        ;;
esac

if [ "$fails" -gt 0 ]; then
    echo "legal-check: $fails problem(s). Nothing was committed. Review every reported file before approving anything." >&2
    exit 1
fi
echo "legal-check ($MODE): clean"
