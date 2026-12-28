# Reuse and provenance

Licence facts for code that is not original to this repository. The project is GPL-3.0-or-later; every C source and
header, script, hook and tool carries an SPDX line. Build files, patches and dot-files carry none; they follow the
project licence or that of the code they patch. This file records only licence and derivation, no game data.

## Third-party code in the tree

| Path | Origin | Licence |
|---|---|---|
| `lib/ModernGekko` (submodule, pinned by the superproject commit) | ModernGekko, with the DolRecomp and Dolphin runtime pieces it vendors | GPL-3.0-or-later (nested projects keep their own notices) |
| `native/ios_info.[ch]` | Table of IOS versions derived from Dolphin's IOS version-info source; the file header keeps the Dolphin copyright and states the derivation | GPL-2.0-or-later (compatible with GPL-3.0-or-later) |
| `native/dvd.c` (the three `DRIVE_*` values) | The drive information answer in Dolphin's `Source/Core/Core/HW/DVD/DVDInterface.cpp`; inferred from equal values and order, stated in the file header | GPL-2.0-or-later (compatible with GPL-3.0-or-later) |
| `native/boot.c` (low-memory fields) | Names and order close to `src/boot.c` of GXRuntime in `lib/ModernGekko`; inferred from the comparison, stated in the file header | GPL-3.0-or-later |
| `patches/` | Changes against ModernGekko, DolRecomp and the Aurora copy in the vendored runtime, applied to the local checkout by `scripts/apply-patches.sh` | Same licence as the code they patch |
| `patches/recompcore/0044-aurora-finish-the-picture.patch` (the shader in `finish.cpp`) | Written here from knowledge of two methods, without either vendor's code at hand: edge smoothing after NVIDIA's FXAA by Timothy Lottes (thresholds and search as its 3.11 quality variant is known for; the licence of NVIDIA's own source was not checked), and contrast adaptive sharpening after AMD's FidelityFX CAS (square-root weight and its limit). To the author's knowledge no line is copied; AMD's MIT notice is kept in the file all the same | Same licence as Aurora, with AMD's MIT notice |
| `launcher/ui/fonts/NotoSans-Regular.ttf`, `NotoSans-Bold.ttf` | Noto Sans 2.015, Copyright 2022 The Noto Project Authors (https://github.com/notofonts/latin-greek-cyrillic), unchanged from the Arch Linux package noto-fonts 1:2026.12.01-1. The licence is the one named in the fonts' own name table; the package's licence file names Apache-2.0 instead | OFL-1.1 (`launcher/ui/fonts/OFL.txt`); bundled with, not part of, the GPL code |
| `tests/fpu/madd_test.c` (the `ref_*` functions) | Copies, changed only by formatting, of `ni_madd_msub`, `ppc_fmadd_op`, `ppc_ps_madd_op`, `ppc_ps_madds0` and `ppc_ps_madds1` from `GXRuntime/src/core/cpu_interpreter_float.c` in `lib/ModernGekko` (GXRuntime's `THIRD_PARTY.md` says its PPC core follows Dolphin's interpreter, GPL-2.0-or-later), kept as the reference the live code is compared with; the file header states the derivation | GPL-3.0-or-later |

## Code from the author's earlier project

The author's earlier project (chainbound, GPL-3.0-or-later, same sole author) supplied the starting point for these
files, which were then changed here:

- `native/sym_map.[ch]`, `native/hooks.[ch]`, `native/events.[ch]`, `native/threads.[ch]`, `native/dvd.[ch]`,
  `native/timers.c` (retrace part), `native/locked_cache.[ch]`, `native/gxfifo.[ch]`, `native/interp.[ch]` (from its `native/fallback.[ch]`), `native/gx_shadow.[ch]pp` (parser
  bounds, nesting limit, two Aurora commands, and display-list writes attributed to the caller added here),
  `native/gx_hooks.{cpp,h}` (the shadow-mode call handlers of chainbound's `native/gx_aurora.cpp` at `7736b91`, its last change before chainbound `081d55b`: argument
  repacking and the compare loop kept; the game constants moved to a private layout file, the hook table limited to
  names in the verified map, the headless start and the omit switch added here, the dump count switch added here, the by-name mode and its check written here; the per-frame texture-content hashing (XXH3 of the texture bytes, once per displayed frame) kept as in chainbound), parts of
  `native/runner.c` and `native/system.c`.
- `patches/recompcore/0046-aurora-texture-packs.patch`: the value of a missing texture coordinate in `shader.cpp`.
- `scripts/extract-disc.sh`, `scripts/build-linux.sh`, `scripts/module-build.sh` (the module build command of `scripts/build-linux.sh`), `scripts/apply-patches.sh`, `.clang-format`, `LICENSE`.
- `tools/` top level and `tools/sdk_symbols`. The reverse-engineering helpers in `tools/re/` came from the same author's
  untracked notes of that project, and `tools/re/fsum.py`, `tools/re/game_refs.py`, `tools/re/gxsum.py` and
  `tools/re/stateuse.py` were written here.
- `tools/rvz.py` is a reader for the WIA/RVZ disc image format from the author's earlier project, where no record of
  how it was written survives. A comparison with Dolphin's reader and format description found no copied code: what
  they share is set by the file format (inference from that comparison).

## Written from behaviour and public specifications

- Clean-room code: the audio library (`native/rvlax*.[ch]`), the controller library (`native/wpad.[ch]`,
  `native/host_input.[ch]`, `native/kpad.[ch]`, `native/kpad_hooks.[ch]`, `native/kpad_tuning.[ch]`, `native/kpad_sample.h`), save
  storage (`native/nand.[ch]`), console settings (`native/sc.[ch]`), video (`native/vi.[ch]`), mesh arithmetic
  (`native/mesh*.[ch]`), power and reset events (`native/stm.[ch]`) and the palette records in `native/gx_hooks.cpp`. A
  specification author described the behaviour; a separate implementer wrote the code from that description, public
  documentation, this repository's code, the sources of Aurora and GXRuntime and run-time measurements, without
  disassembly or decompiled code. Later diagnostics and the measured change map of the audio library came from the
  specification side. The sources of each part are kept in the author's private notes and not in the tree.
- New code written to the behaviour of the functions it replaces: `native/gx.c`, `native/gx_sync.[ch]`, `native/ai.[ch]`,
  `native/os.[ch]`, the report formatter of `native/system.c`, `native/inflate_hooks.[ch]` (an adapter to zlib-ng), and the
  timer part of `native/timers.[ch]`. The replaced functions of `native/dvd.c` started from chainbound. The author had
  read the disassembly of the functions to identify them; no code was transcribed from it, but this was not a clean-room
  process.
- The launcher (`launcher/`) was written here. Another project's launcher was looked at for its appearance only; no code,
  art, logo or font was taken from it. Its readers of the disc's letters and sound (`launcher/disc_*.[ch]pp`) were
  written here from the look of the data and the public description of the console's ADPCM format.
- New host-side code that replaces no library function: `native/gx_aurora.{cpp,h}`, `native/gx_layout.[ch]pp`,
  `native/gx_copies.[ch]pp`, `native/audio.[ch]`, `native/audio_sink.[ch]`, `native/host_sdl.[ch]`, `native/pace.[ch]`,
  `native/realtime.[ch]`, `native/picture.[ch]`, `native/player_options.[ch]`, `native/pad_script.[ch]`, `native/speaker.[ch]`, `native/module_path.[ch]`,
  `native/game_menu.[ch]pp`, `native/menu_keys.[ch]pp`, `native/state.[ch]`, `native/state_file.[ch]`, `native/state_io.[ch]`,
  `native/camera.[ch]`, `native/skip_intro.[ch]`, `native/texture_pack.[ch]pp`, and the
  measuring tools `native/axprobe.[ch]` and `native/kpadprobe.[ch]`.

## External tools and references

- `scripts/extract-disc.sh` downloads a pinned release of the third-party tool nodtool to `build/`; it is not part
  of the tree and not redistributed. Its licence is MIT OR Apache-2.0 (`license` field of its `Cargo.toml` at tag v2.0.0-alpha.10, the pinned release; licence files `LICENSE-MIT` and `LICENSE-APACHE` in its repository root, file bodies not read).
- The runner links Aurora, which sits inside the `lib/ModernGekko` submodule under its own
  MIT licence (`GXRuntime/graphics/aurora/LICENSE`, Luke Street). Its configure step downloads four pinned packages to
  `build/`, not tracked and not redistributed: the prebuilt Dawn package at tag v20260618.032059 (BSD-3-Clause
  upstream; the package ships no licence file; Aurora pins no hash, so `patches/recompcore/` pins the x86-64 Linux one),
  imgui v1.91.9b-docking (MIT, hash pinned), RmlUi at commit f9b8c9e (MIT, as are the container headers it bundles; hash
  pinned; Aurora changes one of its files while configuring; its debugger library, built with it but linked into no
  program here, embeds the font Courier Prime Code, OFL-1.1) and Tracy at commit 6789e7d (BSD-3-Clause). It links installed system
  libraries: SDL3 (Zlib), libxxhash
  (BSD-2-Clause), GoogleTest (BSD-3-Clause), abseil (Apache-2.0), zlib (Zlib), libpng (libpng-2.0), FreeType (used
  under the FTL), SQLite (public domain) and zstd (used under BSD-3-Clause). Aurora's graphics API layer mirrors the
  console library's private state and initialisation order; how it was written is not documented there and has not been
  checked here.
- The runner itself also links the installed zlib-ng (Zlib licence) for its native replacement of the game's zlib
  decompression (`native/inflate_hooks.c`), and the launcher to read the disc's files; no zlib or zlib-ng code is copied
  into the tree.
- `tools/sdk_symbols` reads symbol maps from public decompilation projects checked out by the user, outside the
  repository, as references for names and layout. No code or data from them is copied into the tree.
