<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# SDK symbol map builder

Locates the Revolution SDK functions inside a stripped `main.dol` and writes a DolRecomp symbol map plus
a coverage report. Both outputs are derived from the game binary, so they are written under `private/maps/`
and are not committed unless approved after a legal review.

Pure Python standard library; no third-party packages.

## What it does

`main.dol` ships with no symbols. The SDK is recompiled into the game but its function names are gone. This tool recovers them with three methods, strongest first:

1. **dsy** (currently absent, awaiting a clean-room rewrite; the pipeline skips it when `dsy.py` is missing) — runs a signature-database opcode checksum
   over every discovered function. Build-independent, so it matches across SDK build dates, but only where
   a function's checksum is in the database. Demangled-C++ collisions and non-unique names are dropped.
2. **layout** — places a reference decompilation's object files onto our DOL by voting on exact
   (offset, size) agreements. A placement is only trusted with at least four matched functions, or two
   with one corroborated by a dsy anchor, which rules out coincidental matches.
3. **order** — within a single SDK library, aligns our function sizes against each decompilation's ordered
   function list by longest common subsequence, voting across projects. Used to fill functions the two
   stronger methods miss (whole objects that drifted between build dates, e.g. most of AX).

A per-library cluster filter and name deduplication remove misplaced names, so every SDK name lands in the
SDK code region and each name maps to a single address.

### Confidence

Measured by a holdout against the geometric (layout) names:

- **high** — dsy, layout, or order agreed by two or more decompilations: ~99% correct.
- **medium** — order from one decompilation, adjacent to a known anchor.
- **low** — order from one decompilation, no adjacent anchor: ~91% correct; verify before relying on it.

## Reference decompilations (not vendored)

The layout and order methods read symbol maps from these decompilation projects. They are **references
only** — nothing from them is copied into this repository, and they are not committed. Check them out
somewhere outside the repo and point `--decomps` at the parent directory:

| Directory under `--decomps` | Project |
|---|---|
| `ogws/config/RSPE01_01` | [doldecomp/ogws](https://github.com/doldecomp/ogws) |
| `ss/config/SOUE01` | [zeldaret/ss](https://github.com/zeldaret/ss) |
| `Petari/config/RMGE01` | [SMGCommunity/Petari](https://github.com/SMGCommunity/Petari) |
| `mkw/config/RMCP01` | [doldecomp/mkw](https://github.com/doldecomp/mkw) |
| `wii-news-channel/config/HAGE` | [hotlandsoftware/wii-news-channel](https://github.com/hotlandsoftware/wii-news-channel) |
| `xenoblade/config/jp` | a Xenoblade Chronicles decompilation |

Any subset works; more projects give better `order` corroboration. `totaldb.dsy` comes from a Dolphin checkout
Dolphin tree and needs no checkout.

## Usage

```sh
python3 tools/sdk_symbols/build_map.py --id DISCID --dol /path/to/main.dol --decomps /path/to/decomps
# or: SDK_DECOMPS=/path/to/decomps python3 tools/sdk_symbols/build_map.py --id DISCID --dol ...
```

Writes `private/maps/DISCID.map` and `private/maps/DISCID.coverage.md`. `--out` changes the directory.

DolRecomp consumes the map with `--map private/maps/DISCID.map`, which exposes each function as
`DOLRECOMP_SYMBOL_<name>` for the native runtime's hook table to key on.

## Files

| File | Role |
|---|---|
| `ppcdol.py` | DOL loader, minimal Broadway decoder, function discovery and call graph |
| `dsy.py` | (not in the tree) signature-database loader and checksum matcher |
| `refmap.py` | reads decomp-toolkit `splits.txt` / `symbols.txt` |
| `align.py` | object layout placement, order fill, and the name/confidence resolver |
| `libalign.py` | per-library LCS alignment with cross-decomp voting |
| `slotfill.py` | names a function when a decomp brackets it uniquely by size |
| `declutter.py` | drops dsy collisions, mislocated libraries and duplicate names |
| `table.py` | the "Layer to cut" functions the coverage report tracks |
| `pipeline.py` | runs the stages in order |
| `build_map.py` | CLI entry point; writes the map and coverage report |
