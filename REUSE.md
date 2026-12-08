# Reuse and provenance

Licence facts for code that is not original to this repository. The project is GPL-3.0-or-later; every C source and
header, script, hook and tool carries an SPDX line. Build files, patches and dot-files carry none; they follow the
project licence or that of the code they patch. This file records only licence and derivation, no game data.

## Third-party code in the tree

| Path | Origin | Licence |
|---|---|---|
| `lib/ModernGekko` (submodule, pinned by the superproject commit) | ModernGekko, with the DolRecomp and Dolphin runtime pieces it vendors | GPL-3.0-or-later (nested projects keep their own notices) |
| `native/ios_info.[ch]` | Table of IOS versions derived from Dolphin's IOS version-info source; the file header keeps the Dolphin copyright and states the derivation | GPL-2.0-or-later (compatible with GPL-3.0-or-later) |
| `patches/` | Changes against ModernGekko and DolRecomp, applied to the local checkout by `scripts/apply-patches.sh` | Same licence as the code they patch |

## Code from the author's earlier project

The author's earlier project (chainbound, GPL-3.0-or-later, same sole author) supplied the starting point for these
files, which were then changed here:

- `native/sym_map.[ch]`, `native/hooks.[ch]`, `native/events.[ch]`, `native/threads.[ch]`, `native/dvd.[ch]`,
  `native/timers.c` (retrace part), `native/locked_cache.[ch]`, parts of `native/runner.c` and `native/system.c`.
- `scripts/extract-disc.sh`, `scripts/build-linux.sh`, `scripts/apply-patches.sh`, `.clang-format`, `LICENSE`.
- `tools/` top level and `tools/sdk_symbols`. The reverse-engineering helpers in `tools/re/` came from the same author's
  untracked notes of that project, and `tools/re/fsum.py` and `tools/re/game_refs.py` were written here.

## Written from behaviour and public specifications

- `native/gx.c`, `native/audio.c`, `native/axtrace.c`, `native/audio_sink.[ch]` and `native/rvlax*.[ch]` are new code
  written to the observed behaviour of the functions they replace. The audio library was written under a clean-room
  process with separate specification and implementation roles; its sources and open questions are kept in the
  author's private notes and not in the tree.

## External tools and references

- `tools/rvz.py` is the author's own reader for the WIA/RVZ disc image format, written to the public format
  description that Dolphin ships (`docs/WiaAndRvz.md`). By comparison it contains no code from Dolphin's reader: it
  handles one compression method and zero-fills the generated padding data instead of reproducing it (inference; no
  record of the original writing session survives).
- `scripts/extract-disc.sh` downloads a pinned release of the third-party tool nodtool to `build/`; it is not part
  of the tree and not redistributed. Its licence is MIT OR Apache-2.0 (`license` field of its `Cargo.toml` at tag v2.0.0-alpha.10, the pinned release; licence files `LICENSE-MIT` and `LICENSE-APACHE` in its repository root, file bodies not read).
- `tools/sdk_symbols` reads symbol maps from public decompilation projects checked out by the user, outside the
  repository, as references for names and layout. No code or data from them is copied into the tree.
