# SPDX-License-Identifier: GPL-3.0-or-later
"""Counts lines that look like hardcoded game references in a source tree.

usage: game_refs.py ROOT [--game REGEX] [PATH...]

For every tracked file under ROOT (or only the given PATHs), prints the number of lines holding a game-memory
address (0x8xxxxxxx, 0x9xxxxxxx, r13/r2 with an offset) and, when --game is given, lines matching REGEX
(for example a disc ID). Regex false positives are possible, so read a flagged file before judging it.
"""
import re
import subprocess
import sys

ADDR = re.compile(r"0x[89][0-9A-Fa-f]{7}(?![0-9A-Fa-f])|\br(?:13|2)\s*[-+]\s*0x[0-9A-Fa-f]+", re.I)


def main():
    args = sys.argv[1:]
    if not args:
        sys.exit(__doc__)
    root, args = args[0], args[1:]
    game = None
    if args[:1] == ["--game"]:
        if len(args) < 2:
            sys.exit("--game needs a regex")
        game, args = re.compile(args[1], re.I), args[2:]
    files = args or [
        l.split("\t", 1)[1]
        for l in subprocess.check_output(["git", "-C", root, "ls-files", "-s"], text=True).splitlines()
        if not l.startswith("160000")
    ]
    for f in files:
        try:
            lines = open(root + "/" + f, errors="ignore").read().splitlines()
        except OSError as e:
            sys.exit("cannot read %s: %s" % (f, e))
        a = sum(1 for l in lines if ADDR.search(l))
        g = sum(1 for l in lines if game and game.search(l))
        if a or g:
            print(f"{a:5d} addr-lines {g:5d} game-lines  {f}")


main()
