# Tools

Scripts for analysing your own copy of the game and for working on this repository. The build does not call them;
`sdk_symbols/` made the symbol map in `maps/`. Their Python packages are in `requirements.txt`. Most scripts show
at the top how to call them; `extract.py --help` lists its options.

| Script | Purpose |
|---|---|
| `dol.py` | Prints the section table of an executable |
| `coverage.py` | Disassembles an executable and counts its instructions and functions |
| `extract.py` | Lists a disc image and extracts its files |
| `rvz.py` | Reader for RVZ disc images, used by `extract.py` |
| `sdk_symbols/` | Builds a first symbol map; see [its page](sdk_symbols/README.md) |
| `re/dis.py` | Disassembles a range of addresses |
| `re/fsum.py` | Summarises functions: size, calls, strings and global data |
| `re/gxsum.py` | Summarises graphics functions and the commands they write |
| `re/stateuse.py` | Lists the accesses to a state block reached through a pointer |
| `re/sdastore.py` | Finds the loads and stores of one global variable |
| `re/str.py` | Prints the text at given addresses |
| `re/strrefs.py` | Lists the texts a range of code refers to |
| `re/xcalls.py` | Lists the calls into a range of code from outside it |
| `re/game_refs.py` | Counts lines of a source tree that look like game addresses |
| `re/imgdiff.py` | Compares screenshots pixel by pixel |
| `re/sheet.py` | Puts several pictures on one labelled sheet |
| `re/make_patch.sh` | Writes a patch for `patches/` from the changed files |
