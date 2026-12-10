# Thawmere

A personal, private static recompilation of a Wii game. DolRecomp translates the game's PowerPC code to C, and
that C is compiled to a native x86-64 library on your own machine. A native runner replaces the Wii SDK
functions that would reach hardware or the IOS coprocessor.

Status: early. The headless runner starts the recompiled game, reads the disc files, runs the retrace and audio
clocks and plays the opening movies. Graphics through Aurora are opt-in and unfinished (`THAWMERE_GX=aurora`): the
title screen and, with a scripted button press (`THAWMERE_PAD`), the first menu render, at the console's aspect ratio
and a chosen render size. There is no save support and no real controller input yet. Audio has two paths: a silent
stand-in, and an opt-in native audio library (`THAWMERE_RVLAX=1`) that needs a private layout descriptor and produces
samples for a host sink or a WAV file.

## Legal

- **Not affiliated with or endorsed by Konami, Climax Studios or Nintendo.** All trademarks belong to their owners.
- **This repository contains no game data, no game code, no recompiled output and no encryption keys.** You must
  supply a copy of the game dumped from a disc you own. Everything derived from it stays on your machine, in
  git-ignored locations outside the tracked tree.
- **Personal use only.** Do not publish builds: the recompiled module is derived from the game's code.
- A guard (`scripts/legal-check.sh`) runs on every commit and push once the hooks are installed (`scripts/build-linux.sh` installs them). It is a safety net with known limits, not proof that nothing slipped through.

## Layout

| Path | Purpose |
|---|---|
| `CMakeLists.txt` | Root CMake project that wires in ModernGekko |
| `native/` | The runner: loads the recompiled module, sets up memory, runs it and replaces system functions by name through a private symbol map |
| `lib/ModernGekko` | Git submodule (GPL-3.0-or-later): DolRecomp, the module tooling and the runtime pieces, pinned to a commit |
| `tools/` | Python helpers: DOL and RVZ inspection, SDK symbol map builder (`sdk_symbols/`), reverse-engineering scripts (`re/`) |
| `patches/` | Fixes for third-party code (ModernGekko, DolRecomp, Aurora) applied to the local checkout by `scripts/apply-patches.sh` |
| `scripts/` | Build, patch applier, disc extraction, legal guard, hook installer |
| `tests/` | Unit tests with made-up data (build targets outside the default build) and the legal guard's self-test |
| `private/`, `build/` | Not committed (game data, notes, build output) |

## Setup

```sh
git clone --recursive <repo> && cd <repo>
scripts/install-hooks.sh        # enables the legal guard on commit and push
tests/legal-check/selftest.sh   # optional: proves the guard works
```

Put your own dump of the game in `private/`, then run `scripts/extract-disc.sh` and `scripts/build-linux.sh`.

The runner links Aurora, so the build needs SDL3, libxxhash, GoogleTest, abseil, zlib, libpng, freetype, sqlite3 and
zstd installed, and a first configure downloads Aurora's prebuilt Dawn package, imgui and Tracy into `build/`.

```sh
build/linux-x86_64/native/thawmere-native [--game <extracted dir>] [--module <g*_recomp.so>] \
  [--map FILE] [--verified-map FILE] [--ax-layout FILE] [--limit N]
```

Without options the runner takes the game extracted under `private/extracted/`, the module the build recorded and the
symbol maps `private/maps/<disc ID>.map` and `private/maps/<disc ID>.verified.map` (`address size name` per line,
built on your machine with `tools/sdk_symbols`; the second one overrides the first) and the audio layout descriptor
`private/maps/<disc ID>.ax-layout` (used only with `THAWMERE_RVLAX=1`) and the graphics layout descriptor
`private/maps/<disc ID>.gx-layout` (used with `THAWMERE_GX=shadow`, and with `THAWMERE_GX=aurora` when `THAWMERE_GX_BYNAME=1`). It is headless unless `THAWMERE_GX=aurora` is set, and prints a
report when it stops: stop reason, call stack and every hardware register access by device.

| Variable | Effect |
|---|---|
| `THAWMERE_TRACE=<n>` | Prints the first `n` hardware register accesses and instructions run outside the module |
| `THAWMERE_CALLS=1` | Lists the distinct call targets, marking replaced ones (`THAWMERE_CALLS_RANGE=<lo-hi>` limits the range) |
| `THAWMERE_TAIL=<n>` | Prints the last `n` call targets before the stop |
| `THAWMERE_WATCH=<addr,...>` | Prints arguments and call stack on entry to each address |
| `THAWMERE_SKIP=<addr,...>` | Makes each address return 0 instead of running |
| `THAWMERE_PEEK=<addr,...>` | Prints the memory word at each address when the run ends |
| `THAWMERE_DVD=<any value>` | Logs each disc read when the variable is set |
| `THAWMERE_RVLAX=1` | Turns on the native audio library; it stays off, with the reason printed, when the descriptor is missing or a name it needs is not on the verified list |
| `THAWMERE_RVLAX_POISON=links\|internal\|all` | Fills the library's private words with a marker, to find reads of state it should not need |
| `THAWMERE_RVLAX_DUMP=1` | With the native audio library: after its report, prints the state it keeps on the host side (depop values and each owned voice's processing record), to compare two runs where guest memory cannot show a difference; `0` or unset is off, any other value is reported and ignored |
| `THAWMERE_AUDIO_SINK_FILE=<file>` | Writes the library's output as a 32 kHz 16-bit stereo WAV; the file must lie inside `private/` |
| `THAWMERE_AXTRACE=<file>` | Records calls into the audio library by name with their arguments, for measuring; the runner refuses to start when the native audio library is active and this is set (see `native/axtrace.h` for the `THAWMERE_AXTRACE_*` settings) |
| `THAWMERE_AXPROBE=<file>` | Measures the audio voice setters: calls them many times on scratch memory with made-up arguments and writes what changed (and the coefficient helper over all inputs); the file must lie inside `private/`; takes arena memory, so not for baseline runs; skipped, with a message, when `THAWMERE_AXTRACE` is set |
| `THAWMERE_AXFRAMEPROBE=<file>` | Measures which parameter bytes each change-flag bit makes the audio library's own frame function copy: from audio frame `THAWMERE_AXFRAMEPROBE_AT` (decimal, 1 to 1000000, default 3000) it acquires one voice through the game's own acquire function, makes its parameter bytes differ from its parameter block, sets one flag bit per frame, writes which block bytes took the new values, puts voice and block back after each frame to their state two frames after the acquire, limits the block bytes it touches to the gap before the next voice's block and frees the voice at the end; the file must lie inside `private/`; not for baseline runs; skipped, with a message, when `THAWMERE_RVLAX`, `THAWMERE_AXTRACE` or `THAWMERE_AXPROBE` is set (other than `0`) |
| `THAWMERE_PAD=<retrace:mask,...>` | Scripted controller for testing: controller 1 connects when the game registers its connect callback (needs the KPAD names in the private map) and, from each listed retrace (decimal, strictly increasing, at most 64 steps), holds the buttons of the hexadecimal mask (no `0x`); an invalid script is reported and no controller is connected |
| `THAWMERE_GX=aurora` | Opens a window and renders the game's graphics commands with Aurora; a frame is shown at each display copy; closing the window stops the run; Aurora keeps its shader and pipeline caches in `~/.local/share/Thawmere/`; `shadow` stays headless and compares the registers of the game's command stream with the ones Aurora's graphics API produces for the same calls (hooks only for names on the verified list; needs the graphics layout descriptor), compares each texture copy field by field (Aurora's copy gets a destination of the size the copy writes), sorts the game's CP vertex descriptor and attribute-format writes by where their pipe store was made, and also parses each call's game stream after its first draw (the sort needs a module built at `OPT_LEVEL=0`); any other value is reported and the run stays headless |
| `THAWMERE_GX_BYNAME=1` | With `THAWMERE_GX=aurora`: the functions in the layout's `byname_replace` list are replaced by Aurora's graphics API (the game's function does not run; its bytes come from Aurora, in program order with the game's other command bytes). Aurora's own graphics set-up runs before the game's; a replaced `GXBegin` is closed after the game's last vertex byte, counted with the vertex size the CP vertex registers decoded from the bytes sent to Aurora give (Aurora's API size is kept as a cross-check count); a replaced `GXCopyTex` gives Aurora a destination of the size the copy writes (the copy source, halved with the box filter), not the declared destination size; a replaced `GXGetProjectionv` answers from Aurora's projection; the layout's `dirty_state` word and `dirty_vat` byte are watched where the game's code would send the dirty state, and the report counts each time one is found set; a colour-index texture loaded by a replaced function gets the TLUT register the game would send, read from the layout's TLUT region keys (Aurora's own when they are absent or the game installed another region callback). `GXInit` is hooked in every graphics mode: its hook starts Aurora's state, and the by-name mode refuses to start without it. The by-name mode also replaces the graphics synchronisation and FIFO functions (FIFO set-up, save and status, break point, draw sync, draw done, abort) with native ones that treat every command as consumed once Aurora has it, registers none of the headless stand-ins for them, and sends the write-gather pipe's bytes only to Aurora (no FIFO registers, no copy in memory); it refuses to start when the layout lacks the six FIFO object keys, when `GXBegin` or `GXCallDisplayList` ends up not replaced, or when one of these functions cannot be hooked. It also hooks the video functions: each configured render mode's embedded frame buffer size goes to Aurora while the game's `VIConfigure` still runs; instead of reading video registers, the next-field and current-line getters answer from the native retrace tick and the scan-mode getter from the last configured render mode; the tick, as in the other modes, starts when the game's `VIInit` returns. It refuses to start when the layout lacks the three render mode keys, when the map lacks the retrace state the tick needs, or when `VIInit`, `VIConfigure` or one of the three getters cannot be hooked (the game's other video functions still run, and their register writes and the A/V encoder set-up are ignored and reported). With `THAWMERE_GX=shadow`: the by-name check, which compares that command stream with the game's at draws and display-list calls, each texture copy field by field (source, destination, format, size, clear; display copies are counted), each replaced `GXBegin`'s vertex byte count with the game's, sorts the game's CP vertex descriptor and attribute-format writes, before and after a call's first draw, by where their pipe store was made (inside or outside the graphics library, or in a display list), and counts pipe stores made from inside replaced functions (both by-name modes count these; this count and the sort need a module built at `OPT_LEVEL=0`, which sets the program counter at each instruction). `0` or unset is off; any other value is reported and the mode stays off; without `THAWMERE_GX=aurora` or `shadow` it is reported and ignored. A malformed `byname_replace`, `bp_sent_not`, `dirty_state` or `dirty_vat` key, a TLUT region key set that is incomplete or puts `tlut_region_register` past `tlut_region_size`, a FIFO object key set that is incomplete or puts a word outside `fifo_object_size`, or a render mode key set that is incomplete or misaligned, in the layout stops `THAWMERE_GX=shadow` from starting, and `THAWMERE_GX=aurora` when `THAWMERE_GX_BYNAME=1`, which also refuses a `byname_replace` naming `GXBegin` without `dirty_state` |
| `THAWMERE_GX_OMIT=<name,...>` | With `THAWMERE_GX=shadow`: leaves these hooks out (a name that is not a hook is reported); `GXInit` cannot be left out |
| `THAWMERE_GX_DUMP_AT=<n>` | With `THAWMERE_GX=shadow`: prints both command streams and the differing compare points from compare point `n` - 3; a value that is not a number is reported and ignored |
| `THAWMERE_GX_DUMP_COUNT=<n>` | With `THAWMERE_GX=shadow`: number of calls printed after `THAWMERE_GX_DUMP_AT` (default 60, at most 1000000); an invalid value is reported and 60 is used, a larger one is reported and 1000000 is used |
| `THAWMERE_GX_BACKEND=<name>` | Aurora backend: `auto` (default), `vulkan`, `opengl` or `null`; anything else falls back to `auto` |
| `THAWMERE_GX_SHOTS=<n,...>` | Saves the frames shown at these retraces as PNG files in `private/shots/` (create the folder first); a file holds the rendered picture at its render size, so with `THAWMERE_RES` other than `auto` it is not stretched to the aspect ratio |
| `THAWMERE_GX_DUMP=<n>` | Writes the graphics command bytes of the frame shown at retrace `n` to `private/shots/` |
| `THAWMERE_ASPECT=16:9\|4:3` | The console's aspect setting reported to the game (default `16:9`); with `THAWMERE_GX=aurora` the picture keeps this aspect ratio, centred in the window; any other value is reported and `16:9` is used |
| `THAWMERE_RES=<size>` | Render size with `THAWMERE_GX=aurora`: `auto` (the window's size; default), `native` (the game's own 640x480), `2x` to `8x` (multiples of native; `1x` is native) or `480p` to `3840p` (a line count, such as `1080p`); the picture is then scaled to the window; any other value is reported and `auto` is used |

## License

GPL-3.0-or-later (see `LICENSE`), matching ModernGekko and DolRecomp.
