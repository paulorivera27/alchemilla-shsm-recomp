# Reuse and provenance

Licence facts for code that is not original to this repository. The project is GPL-3.0-or-later; every C source and
header, script, hook and tool carries an SPDX line. Build files, patches and dot-files carry none; they follow the
project licence or that of the code they patch. This file records only licence and derivation, no game data. "Not
redistributed" is said of this repository; what the download contains is listed under the parts that are not in it.

## Third-party code in the tree

| Path | Origin | Licence |
|---|---|---|
| `extern/RecompCore` (submodule, pinned by the superproject commit) | RecompCore with GXRuntime, a fork of Dolphin; the build uses `GXRuntime/src/core`, `GXRuntime/include`, `module-template` and the `StaticRecomp` headers | GXRuntime GPL-3.0-or-later; Dolphin mostly GPL-2.0-or-later, compatible with GPL-3.0 in aggregate as its `COPYING` states |
| `extern/DolRecomp` (submodule, pinned by the superproject commit) | DolRecomp | GPL-3.0-or-later |
| `extern/DolRecomp/extern/tomlc17` (submodule of DolRecomp, pinned by its commit) | tomlc17, a TOML reader, Copyright CK Tan; linked into the recompiler only | MIT |
| `scripts/module-build.sh` | Its steps, compiler flags and output layout follow the port tool of ModernGekko (`tools/moderngekko_port.cpp` at [`edd460a`](https://github.com/ExpansionPak/ModernGekko/commit/edd460adad0e82b56909af1d793642c83b6d31c8)), which it replaces; written anew as a shell script, as the file header states | GPL-3.0-or-later |
| `tools/module_tables/module_tables.cpp` | Writes the same tables as `gen_module_tables.py` of RecompCore's module template, whose behaviour it follows; written in C++ for this project, as the file header states | GPL-3.0-or-later |
| `licences/` | Licence texts of Dawn, of the starter of AppImage files and of what each of them contains, joined to one file each | As each text says |
| `extern/aurora` (submodule, pinned by the superproject commit) | Aurora, Copyright Luke Street | MIT |
| `patches/aurora/0000-recompcore-fork.patch` | The changes RecompCore made to its copy of Aurora (`GXRuntime/graphics/aurora` at `10f7ac4`), since adapted to newer versions of Aurora, with two comments that named another game reworded; its `UPSTREAM.md` describes most of them. RecompCore states the MIT licence for the directory; some comments name Dolphin (GPL-2.0-or-later) as the model, which was not checked further | MIT as RecompCore states it (`patches/aurora/LICENSE`); parts modelled on Dolphin may be GPL-2.0-or-later (compatible with GPL-3.0-or-later) |
| `native/ios_info.[ch]` | Table of IOS versions derived from Dolphin's IOS version-info source; the file header keeps the Dolphin copyright and states the derivation | GPL-2.0-or-later (compatible with GPL-3.0-or-later) |
| `native/dvd.c` (the three `DRIVE_*` values) | Follows the drive information answer in Dolphin's `Source/Core/Core/HW/DVD/DVDInterface.cpp`, as the file header states | GPL-2.0-or-later (compatible with GPL-3.0-or-later) |
| `native/boot.c` (low-memory fields) | Follows `src/boot.c` of GXRuntime in `extern/RecompCore` in names and order, as the file header states | GPL-3.0-or-later |
| `patches/` | Changes against RecompCore, DolRecomp and Aurora, applied to the local checkout by `scripts/apply-patches.sh` | Same licence as the code they patch |
| `patches/aurora/0044-finish-the-picture.patch` (the shader in `finish.cpp`) | Written for this project after two published methods: edge smoothing after NVIDIA's FXAA by Timothy Lottes (thresholds and search as its 3.11 quality variant is known for; the licence of NVIDIA's own source was not checked), and contrast adaptive sharpening after AMD's FidelityFX CAS (square-root weight and its limit). Written without either vendor's code at hand; to the author's knowledge no line is copied. AMD's MIT notice is kept in the file all the same | Same licence as Aurora, with AMD's MIT notice |
| `docs/images/logo.svg`, `docs/images/banner.svg`, `launcher/ui/logo.png` | Drawn for this project. The letters of the banner are outlines of Liberation Serif Regular (Liberation Fonts, OFL-1.1) | GPL-3.0-or-later |
| `launcher/ui/fonts/NotoSans-Regular.ttf`, `NotoSans-Bold.ttf` | Noto Sans 2.015, Copyright 2022 The Noto Project Authors (https://github.com/notofonts/latin-greek-cyrillic), unchanged from the Arch Linux package noto-fonts 1:2026.12.01-1. The licence is the one named in the fonts' own name table; the package's licence file names Apache-2.0 instead | OFL-1.1 (`launcher/ui/fonts/OFL.txt`); bundled with, not part of, the GPL code |
| `tests/fpu/madd_test.c` (the `ref_*` functions) | Copies, changed only by formatting, of `ni_madd_msub`, `ppc_fmadd_op`, `ppc_ps_madd_op`, `ppc_ps_madds0` and `ppc_ps_madds1` from `GXRuntime/src/core/cpu_interpreter_float.c` in `extern/RecompCore` (GXRuntime's `THIRD_PARTY.md` says its PPC core follows Dolphin's interpreter, GPL-2.0-or-later), kept as the reference the live code is compared with; the file header states the derivation | GPL-3.0-or-later |

## Versions of the main parts

| Part | Version | How it gets here |
|---|---|---|
| RecompCore, with GXRuntime | [`cf8ceb8`](https://github.com/ExpansionPak/RecompCore/commit/cf8ceb81b47d6172164cd0572f57aa7624719f33) | Submodule `extern/RecompCore` |
| DolRecomp | [`02e27ac`](https://github.com/ExpansionPak/DolRecomp/commit/02e27aca1c408cfcb2a4079a3a5b5ab3ae39d340) | Submodule `extern/DolRecomp`, with tomlc17 [`8d3766d`](https://github.com/cktan/tomlc17/commit/8d3766ddafa6515417f4885ae6878ef69fac401e) |
| Aurora | [`f77492f`](https://github.com/encounter/aurora/commit/f77492f74b0a81895511220bafa6bdc7e8bb9734) | Submodule `extern/aurora`; `patches/aurora/` changes it |

## Code from the author's earlier project

These files started from an earlier project of the same author (GPL-3.0-or-later) and were changed here:

- `native/sym_map.[ch]`, `native/hooks.[ch]`, `native/events.[ch]`, `native/threads.[ch]`, `native/dvd.[ch]`,
  `native/timers.c` (retrace part), `native/locked_cache.[ch]`, `native/gxfifo.[ch]`, `native/interp.[ch]`,
  `native/gx_shadow.[ch]pp`, `native/gx_hooks.{cpp,h}` (the call handlers of the shadow mode and the texture content
  hashing), and parts of `native/runner.c` and `native/system.c`.
- `patches/aurora/0015-decode-fifo-on-a-thread.patch`: the design of the decode thread.
- `patches/aurora/0046-texture-packs.patch`: the value of a missing texture coordinate in `shader.cpp`.
- `scripts/extract-disc.sh`, `scripts/build-linux.sh`, `scripts/module-build.sh`, `scripts/apply-patches.sh`,
  `.clang-format`, `LICENSE`.
- `tools/` top level, `tools/sdk_symbols` and most of `tools/re`. `tools/re/fsum.py`, `tools/re/game_refs.py`,
  `tools/re/gxsum.py` and `tools/re/stateuse.py` were written for this project.
- `tools/rvz.py` reads the WIA/RVZ disc image format. No record of how it was first written exists; a comparison with
  Dolphin's reader and format description found no copied code; what the two share appears to be set by the file format.

## Written from behaviour and public specifications

- Clean-room libraries: the audio library (`native/rvlax*.[ch]`), the controller library (`native/wpad.[ch]`,
  `native/host_input.[ch]`, `native/kpad.[ch]`, `native/kpad_hooks.[ch]`, `native/kpad_tuning.[ch]`,
  `native/kpad_sample.h`), save storage (`native/nand.[ch]`), console settings (`native/sc.[ch]`), video
  (`native/vi.[ch]`), mesh arithmetic (`native/mesh*.[ch]`), power and reset events (`native/stm.[ch]`) and the
  palette records in `native/gx_hooks.cpp`. A specification author described the behaviour; a separate implementer
  wrote the code from that description, public documentation, this repository's code, the sources of Aurora and
  GXRuntime and run-time measurements, without disassembly or decompiled code. Both roles were carried out by separate
  AI sessions directed by the author. The later diagnostics and the change map of the audio library came from the
  specification side.
- New code written to the behaviour of the functions it replaces: `native/gx.c`, `native/gx_sync.[ch]`,
  `native/ai.[ch]`, `native/os.[ch]`, the report formatter of `native/system.c`, `native/inflate_hooks.[ch]` (an
  adapter to zlib-ng), and the timer part of `native/timers.[ch]`. The functions, and those replaced in
  `native/dvd.c`, were identified by reading their disassembly; no code was transcribed from it, but this was not a
  clean-room process.
- The small C headers in `module/include/` declare the few standard functions the game module uses; written for this
  project from the C standard.
- The launcher (`launcher/`) is original code. The readers of the disc's letters and sound (`launcher/disc_*.[ch]pp`)
  were written from the look of the data and the public description of the console's ADPCM format.
- The files in `maps/`: names, addresses, sizes and offsets, a few flag, count and format values measured in the game,
  one checksum and some settings of our own; none of the game's code, text, pictures or sound. The symbol map was made
  with `tools/sdk_symbols`, which takes the names from public decompilation projects under CC0-1.0. The other files were
  made by examining the game, its disassembly included; most of their names are the ones such projects use, and the rest
  are our own or follow the pattern of their neighbours.
- New host-side code that replaces no library function: `native/gx_aurora.{cpp,h}`, `native/gx_layout.[ch]pp`,
  `native/gx_copies.[ch]pp`, `native/audio.[ch]`, `native/audio_sink.[ch]`, `native/host_file.[ch]`,
  `native/host_sdl.[ch]`, `native/pace.[ch]`, `native/realtime.[ch]`, `native/picture.[ch]`,
  `native/player_options.[ch]`, `native/app_paths.[ch]`, `native/pad_script.[ch]`, `native/speaker.[ch]`,
  `native/module_path.[ch]`, `native/game_menu.[ch]pp`, `native/menu_keys.[ch]pp`, `native/state.[ch]`,
  `native/state_file.[ch]`, `native/state_io.[ch]`, `native/camera.[ch]`, `native/skip_intro.[ch]`
  and `native/texture_pack.[ch]pp`. The analysis settings in `.clang-tidy` were written for this project.

## External tools and references

- `scripts/extract-disc.sh` downloads a pinned release of the third-party tool nodtool to `build/`, or in the
  download to the player's data folder; it is not part of the tree and not redistributed. Its licence is MIT OR
  Apache-2.0 (`license` field of its `Cargo.toml` at tag v2.0.0-alpha.10, the pinned release).
- The runner links Aurora, the submodule `extern/aurora`, under its own MIT licence
  (`LICENSE` there, Luke Street). Aurora also contains magic_enum (MIT). Its configure step downloads four pinned packages to
  `build/`, not tracked and not redistributed: the prebuilt Dawn package at tag v20260807.225922 (BSD-3-Clause
  upstream; the package ships no licence file; Aurora pins no hash, so `patches/aurora/` pins the x86-64 Linux one),
  imgui v1.91.9b-docking (MIT, hash pinned), RmlUi from the fork of Aurora's author at commit f00a0fe (MIT, as are the
  container headers it bundles; hash pinned) and Tracy 0.14.1 (BSD-3-Clause, hash pinned; not downloaded where the
  system has a Tracy package for CMake). It links installed system libraries: SDL3 (Zlib), libxxhash
  (BSD-2-Clause), GoogleTest (BSD-3-Clause), abseil (Apache-2.0), zlib (Zlib), libpng (libpng-2.0), FreeType (used
  under the FTL), SQLite (public domain), zstd (used under BSD-3-Clause) and fmt (MIT; where the system has no fmt 11
  or newer, the configure step downloads fmt 12.1.0, hash pinned, to `build/`, not tracked and not redistributed).
  Aurora's graphics API layer mirrors the console library's private state and initialisation order; how it was written
  is not documented there and has not been checked.
- The runner itself also links the installed zlib-ng (Zlib licence) for its native replacement of the game's zlib
  decompression (`native/inflate_hooks.c`), and the launcher to read the disc's files; no zlib or zlib-ng code is copied
  into the tree.
- Where the system has no SDL3 3.4 or no zlib-ng 2.1, the configure step downloads a pinned release of it to `build/`
  (`cmake/sdl3.cmake`, `cmake/zlib-ng.cmake`: SDL 3.4.10 and zlib-ng 2.3.3, both under the Zlib licence, hashes pinned)
  and links it statically; neither is tracked nor redistributed.
- The download made by `scripts/release-linux.sh` redistributes in built form: this project's programs with the parts
  named above linked in, clang, lld and LLVM (Apache-2.0 with LLVM exceptions) with the headers of clang, and the Ubuntu
  24.04 libraries all of these need. The licence texts are in `share/alchemilla/licences/` of the download;
  `scripts/package-linux.sh` stops when one is missing. The starter of the AppImage file is a pinned release of
  [type2-runtime](https://github.com/AppImage/type2-runtime) (MIT) with libfuse (LGPL-2.1), squashfuse (BSD-2-Clause),
  zstd (BSD-3-Clause), zlib (Zlib), mimalloc (MIT) and musl (MIT) linked in. The sources of the programs and of the
  starter are published beside it.
- `tools/sdk_symbols` reads symbol maps from public decompilation projects checked out by the user, outside the
  repository, as references for names and layout. No code or data from them is copied into the tree.
