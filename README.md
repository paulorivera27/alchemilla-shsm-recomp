# Thawmere

A personal, private static recompilation of a Wii game. DolRecomp translates the game's PowerPC code to C, and
that C is compiled to a native x86-64 library on your own machine. A native runner replaces the Wii SDK
functions that would reach hardware or the IOS coprocessor.

Status: early. The headless runner starts the recompiled game, reads the disc files, runs the retrace clock and the
audio period and plays the opening movies. Graphics through Aurora are opt-in and unfinished (`THAWMERE_GX=aurora`): the
title screen and, with a scripted button press (`THAWMERE_PAD`), the first menu render, at the console's aspect ratio
and a chosen render size. There is no save support and no real controller input yet. Audio runs through a native audio
library that needs a private layout descriptor; its samples go to a WAV file on request and, in the window mode, to the
default playback device through SDL. Headless runs are silent. There is no audio DSP: the OS start-up that would boot
it is replaced by a native function that does nothing.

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
  [--map FILE] [--verified-map FILE] [--ax-layout FILE] [--kpad-layout FILE] [--limit N]
```

The build makes the level 3 game module in `build/linux-x86_64/modules-o3` (`MODULES=3` in `scripts/build-linux.sh`);
`MODULES="0 3"` also makes the level 0 module in `build/linux-x86_64/modules`, and `MODULES=0` only that one, for a
faster first build. Level 3 runs several times faster and gives the same results in every mode, the shadow comparison
included. The runner takes level 3, or level 0 with a note when no level 3 module was built, and prints the level the
module's build manifest records. A level 3 module recorded by an earlier build is still taken after a later `MODULES=0`
build. `--module` overrides the choice. A checkout built before the split has its level 3 module in `modules`: run the
build once more.

Without options the runner takes the game extracted under `private/extracted/`, the module the build recorded (level 3, or
level 0 with a note when no level 3 module was built) and the
symbol maps `private/maps/<disc ID>.map` and `private/maps/<disc ID>.verified.map` (`address size name` per line,
built on your machine with `tools/sdk_symbols`; the second one overrides the first) and the audio layout descriptor
`private/maps/<disc ID>.ax-layout` (required: when it is missing, a check of the native audio library fails or the
native AI library cannot start, the runner stops with exit code 2 and the reason) and the graphics layout descriptor
`private/maps/<disc ID>.gx-layout` (used with `THAWMERE_GX=shadow`, and with `THAWMERE_GX=aurora` when `THAWMERE_GX_BYNAME=1`) and
the controller tuning layout `private/maps/<disc ID>.kpad-layout` (`--kpad-layout` names another file; read with the
measuring build of the controller library and with the native one). The tuning layout has one line per number, `label = map name, type`
(blanks around tokens ignored, `#` starts a comment): label one of `F1` (acc vertical follow rate, `f32`), `N1`/`N2`
(Nunchuk stick dead zone and upper bound, `s32`), `C1`/`C2` (Classic sticks), `T1`/`T2` (Classic triggers), `L1`/`L2`
(Remote and Nunchuk acceleration limit per axis in g, `f32`); the map name must be a row of the verified map with size
4 inside guest memory. The numbers are read when the game's controller library starts. A number that cannot be read
(file missing, line missing or invalid, wrong type, name not in the verified map, size not 4, outside guest memory, a
value that is not finite, a follow rate outside 0 to 1, a limit not above 0, a negative dead zone or an upper bound not
above its dead zone) uses a generic value, and a dead zone and its upper bound always fall back together: follow rate
0.125, no dead zones, upper bounds the full width of each raw field (127, 32767, 255), no acceleration limit. Each
fallback is reported with its reason, never with a value, followed by how many of the nine came from the game's data;
the end-of-run report repeats that count and names any number whose bytes changed since. The run always goes on. It is headless unless `THAWMERE_GX=aurora` is set, and prints a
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
| `THAWMERE_NAND=<dir>` | Folder that holds the console's save storage (the native NAND library: NAND path `/a/b` is `<dir>/a/b`; the game's own files live under `title/00010000/<the disc ID's first four characters as lowercase hex>/data`, made at the first init); an existing folder, absolute or relative to the start directory. Set but empty, or not an existing folder: the run starts and every NAND call but `NANDInit` fails (no fallback). Unset: in a play session (`THAWMERE_GX=aurora`, no `--limit`, `THAWMERE_PAD` not set at all) `$XDG_DATA_HOME/Thawmere/nand` when `XDG_DATA_HOME` is absolute, else `~/.local/share/Thawmere/nand` (made with mode 0700 when missing); any other run gets no saves. Writes are allowed only inside the game's own folder; the start line says where the folder came from, never its path. `THAWMERE_NAND_LOG=1` adds one line per call with its arguments and result, and the folder's path |
| `THAWMERE_RVLAX_POISON=links\|internal\|all` | Fills the library's private words with a marker, to find reads of state it should not need |
| `THAWMERE_RVLAX_DUMP=1` | After the native audio library's report, prints the state it keeps on the host side (depop values and each owned voice's processing record), to compare two runs where guest memory cannot show a difference; `0` or unset is off, any other value is reported and ignored |
| `THAWMERE_AUDIO_SINK_FILE=<file>` | Writes the library's output as a 32 kHz 16-bit stereo WAV; the file must lie inside `private/` |
| `THAWMERE_AXPROBE=<file>` | Measures the audio voice setters: calls them many times on scratch memory with made-up arguments and writes what changed (and the coefficient helper over all inputs); the file must lie inside `private/`; takes arena memory, so not for baseline runs; the replaced setters run natively, so its output is compared with one saved from the game's own setters |
| `THAWMERE_PAD=<retrace:mask,...>` | Scripted controller for testing: controller 1 connects when the game registers its connect callback (needs the KPAD names in the private map) as a Wii Remote with a Nunchuk attached and, from each listed retrace (decimal, strictly increasing, at most 64 steps), holds the buttons of the hexadecimal mask (no `0x`); an invalid script is reported and no controller is connected |
| `THAWMERE_WPAD_STAGE1=1` | Measuring build of the native controller library: the WPAD and Balance Board entry points are replaced by name with native code while the game's own KPAD still runs on top; the `THAWMERE_PAD` controller connects when the game's KPAD registration of its connect callback returns and is sampled 100 times a second of emulated time; unset, empty or 0 is off (the default), any other value is reported and off is used; needs every name in the private map, else the run stops with exit 2. While it and `THAWMERE_KPAD_NATIVE` are off, each of the measuring settings below that is set (not empty) is reported as ignored. Numbers in these settings are plain decimal digits: a blank, a sign or anything after the number makes the value invalid, which is reported and the default used |
| `THAWMERE_KPAD_NATIVE=1` | Native controller library: the KPAD entry points the game calls (init, read, connect callback, pointer parameters, aiming and revise modes) and the WPAD and Balance Board entry points are all replaced by name with native code, and no game code of these libraries runs after start-up; the `THAWMERE_PAD` controller connects when the game registers its controller-1 connect callback, as a Wii Remote with a Nunchuk (or the device of `THAWMERE_WPAD_DEVICE`), lying flat with the pointer off screen; at a connect the pointer is turned on one retrace later and the data format of the device is set then, after which a stretch of records (the samples of one retrace) reports the format change; the tuning numbers come from the controller tuning layout at the first init (a fallback is reported, never a value). The KPAD names must be rows of the verified map, else the run stops with exit 2. Unset, empty or 0 is off (the default: the scripted stand-in on top of the game's own libraries); any other value is reported and off is used; with `THAWMERE_WPAD_STAGE1=1` also set, that is reported and the measuring build is used. `THAWMERE_WPAD_LOG`, `_RATE`, `_STATUS`, `_DEVICE` and `THAWMERE_KPAD_LOG` apply as with the measuring build; `THAWMERE_WPAD_REST`, `THAWMERE_KPAD_DUMP`, `THAWMERE_KPADPROBE` and `_CASES` are reported as ignored. The report adds per-channel lines (samples queued, reads, records, format records, discarded samples, reads with a press, pointer-valid records), the tuning count and any number changed since the init, revise mode values other than 0 and 1 (treated as 0) with their call counts, and call counts |
| `THAWMERE_WPAD_LOG=1` | With the measuring build: the first 64 calls of each replaced function, with arguments and result, on stderr |
| `THAWMERE_WPAD_RATE=<n>` | With the measuring build: samples per second, 60 to 400 (default 100) |
| `THAWMERE_WPAD_STATUS=<n>` | With the measuring build: the library status reported after its init, 0 to 255 (default 3) |
| `THAWMERE_WPAD_DEVICE=<n>` | With the measuring build: what the scripted controller reports: 0 Wii Remote alone, 1 with a Nunchuk (default), 2 with a Classic Controller |
| `THAWMERE_WPAD_REST=<x,y,z>` | With the measuring build: the scripted controller's acceleration at rest, three raw counts separated by commas, each with an optional leading `-` and below 512 in size, no blanks (default 0,0,100: lying flat) |
| `THAWMERE_KPAD_LOG=1` | With the measuring build or native KPAD: one stderr line for each of the game's controller-setup calls (pointer parameters, revise and aiming modes, init) |
| `THAWMERE_KPAD_DUMP=<n>` | With the measuring build: prints every field of the records of the first n reads of the game that return records (n up to 100000) |
| `THAWMERE_KPADPROBE=<file>` | With the measuring build: feeds made-up raw samples to the game's own KPAD once, when the game reads again after its first read that returned a record, calls its read on scratch memory and writes the records it returns; the cases that need the game's own pos parameter pair use the pair (and the revise mode, if any) the game set before, and are skipped when it set no pair; at its end the probe sets the pair and the revise mode again, each only when the game set it, so one the game never set stays at the probe's last value: with `KPADInit` in the map KPAD is left re-initialised with revise mode 0 and the pair 0 and 1, and in aiming mode when `KPADEnableAimingMode` is in the map; without `KPADInit` the pair is left at 0 and 1, and the revise mode at 1 when the game set a pair but no mode (otherwise the probe does not change the mode); the file must lie inside `private/`; takes arena memory, so not for baseline runs |
| `THAWMERE_KPADPROBE_CASES=<set>` | With `THAWMERE_KPADPROBE`: `stage1` (default) the experiments above; `values` writes only the tuning numbers read (values included: the file must lie inside `private/`); `stage2` writes the numbers, runs a pointer-smoothing case on the first channel among 3, 1, 2 and 0 whose reads return records, at the return of the game's first controller-library start (before the game's own set-up calls), and at the probe point stick, trigger, acceleration-limit and acc vertical cases whose inputs follow from the numbers read; every record is written with the raw input of its sample; any other value is reported and `stage1` used |
| `THAWMERE_GX=aurora` | Opens a window and renders the game's graphics commands with Aurora; a frame is shown at each display copy; closing the window stops the run; Aurora keeps its shader and pipeline caches in `~/.local/share/Thawmere/`; `shadow` stays headless and compares the registers of the game's command stream with the ones Aurora's graphics API produces for the same calls (hooks only for names on the verified list; needs the graphics layout descriptor), compares each texture copy field by field (Aurora's copy gets a destination of the size the copy writes), sorts the game's CP vertex descriptor and attribute-format writes by where their pipe store was made, and also parses each call's game stream after its first draw (the sort uses the program counter the module sets before each load and store); any other value is reported and the run stays headless |
| `THAWMERE_GX_BYNAME=1` | With `THAWMERE_GX=aurora`: the functions in the layout's `byname_replace` list are replaced by Aurora's graphics API (the game's function does not run; its bytes come from Aurora, in program order with the game's other command bytes). Aurora's own graphics set-up runs before the game's; a replaced `GXBegin` is closed after the game's last vertex byte, counted with the vertex size the CP vertex registers decoded from the bytes sent to Aurora give (Aurora's API size is kept as a cross-check count); a replaced `GXCopyTex` gives Aurora a destination of the size the copy writes (the copy source, halved with the box filter), not the declared destination size; a replaced `GXGetProjectionv` answers from Aurora's projection; the layout's `dirty_state` word and `dirty_vat` byte are watched where the game's code would send the dirty state, and the report counts each time one is found set; a colour-index texture loaded by a replaced function gets the TLUT register the game would send, read from the layout's TLUT region keys (Aurora's own when they are absent or the game installed another region callback). `GXInit` is hooked in every graphics mode: its hook starts Aurora's state, and the by-name mode refuses to start without it. The by-name mode also replaces the graphics synchronisation and FIFO functions (FIFO set-up, save and status, break point, draw sync, draw done, abort) with native ones that treat every command as consumed once Aurora has it, registers none of the headless stand-ins for them, and sends the write-gather pipe's bytes only to Aurora (no FIFO registers, no copy in memory); it refuses to start when the layout lacks the six FIFO object keys, when `GXBegin` or `GXCallDisplayList` ends up not replaced, or when one of these functions cannot be hooked. It also hooks the video functions: each configured render mode's embedded frame buffer size goes to Aurora while the game's `VIConfigure` still runs; instead of reading video registers, the next-field and current-line getters answer from the native retrace tick and the scan-mode getter from the last configured render mode; the tick, as in the other modes, starts when the game's `VIInit` returns. It refuses to start when the layout lacks the three render mode keys, when the map lacks the retrace state the tick needs, or when `VIInit`, `VIConfigure` or one of the three getters cannot be hooked (the game's other video functions still run, and their register writes and the A/V encoder set-up are ignored and reported). With `THAWMERE_GX=shadow`: the by-name check, which compares that command stream with the game's at draws and display-list calls, each texture copy field by field (source, destination, format, size, clear; display copies are counted), each replaced `GXBegin`'s vertex byte count with the game's, sorts the game's CP vertex descriptor and attribute-format writes, before and after a call's first draw, by where their pipe store was made (inside or outside the graphics library, or in a display list), and counts pipe stores made from inside replaced functions (both by-name modes count these; this count and the sort use the program counter the module sets before each load and store). `0` or unset is off; any other value is reported and the mode stays off; without `THAWMERE_GX=aurora` or `shadow` it is reported and ignored. A malformed `byname_replace`, `bp_sent_not`, `dirty_state` or `dirty_vat` key, a TLUT region key set that is incomplete or puts `tlut_region_register` past `tlut_region_size`, a FIFO object key set that is incomplete or puts a word outside `fifo_object_size`, or a render mode key set that is incomplete or misaligned, in the layout stops `THAWMERE_GX=shadow` from starting, and `THAWMERE_GX=aurora` when `THAWMERE_GX_BYNAME=1`, which also refuses a `byname_replace` naming `GXBegin` without `dirty_state` |
| `THAWMERE_GX_OMIT=<name,...>` | With `THAWMERE_GX=shadow`: leaves these hooks out (a name that is not a hook is reported); `GXInit` cannot be left out |
| `THAWMERE_GX_DUMP_AT=<n>` | With `THAWMERE_GX=shadow`: prints both command streams and the differing compare points from compare point `n` - 3; a value that is not a number is reported and ignored |
| `THAWMERE_GX_DUMP_COUNT=<n>` | With `THAWMERE_GX=shadow`: number of calls printed after `THAWMERE_GX_DUMP_AT` (default 60, at most 1000000); an invalid value is reported and 60 is used, a larger one is reported and 1000000 is used |
| `THAWMERE_GX_BACKEND=<name>` | Aurora backend: `auto` (default), `vulkan`, `opengl` or `null`; anything else falls back to `auto` |
| `THAWMERE_GX_SHOTS=<n,...>` | Saves the frames shown at these retraces as PNG files in `private/shots/` (create the folder first); a file holds the rendered picture at its render size, so with `THAWMERE_RES` other than `auto` it is not stretched to the aspect ratio |
| `THAWMERE_GX_DUMP=<n>` | Writes the graphics command bytes of the frame shown at retrace `n` to `private/shots/` |
| `THAWMERE_ASPECT=16:9\|4:3` | The console's aspect setting reported to the game (default `16:9`); with `THAWMERE_GX=aurora` the picture keeps this aspect ratio, centred in the window; any other value is reported and `16:9` is used |
| `THAWMERE_PACE=0\|1` | With `THAWMERE_GX=aurora`: `1` (default; also when unset or empty) keeps each retrace from running ahead of the wall clock (60000/1001 Hz), so sound and picture are never faster than the console; a run that falls more than 250 ms behind carries on from where it is instead of hurrying; while more than 200 ms of live sound is queued, each new block waits for the queue for at most 50 ms and is then queued anyway. `0` runs as fast as it can and drops sound blocks while more than 500 ms is queued. Any other value is reported and `1` is used; without `THAWMERE_GX=aurora` the variable is reported and ignored. The run's report counts the waits, the restarts and what the live sound dropped or found empty. Use `SDL_AUDIO_DRIVER=dummy` for a silent window run |
| `THAWMERE_RES=<size>` | Render size with `THAWMERE_GX=aurora`: `auto` (the window's size; default), `native` (the game's own 640x480), `2x` to `8x` (multiples of native; `1x` is native) or `480p` to `3840p` (a line count, such as `1080p`); the picture is then scaled to the window; any other value is reported and `auto` is used |

## License

GPL-3.0-or-later (see `LICENSE`), matching ModernGekko and DolRecomp.
