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
| `scripts/` | Build, test runner, patch applier, disc extraction, legal guard, hook installer |
| `tests/` | Unit tests with made-up data (build targets outside the default build) and the legal guard's self-test |
| `private/`, `build/` | Not committed (game data, notes, build output) |

## Setup

```sh
git clone --recursive <repo> && cd <repo>
scripts/install-hooks.sh        # enables the legal guard on commit and push
tests/legal-check/selftest.sh   # optional: proves the guard works
```

Put your own dump of the game in `private/`, then run `scripts/extract-disc.sh` and `scripts/build-linux.sh`. After a
build, `scripts/run-tests.sh` runs the unit tests and the guard self-test.

The runner links Aurora, so the build needs SDL3, libxxhash, GoogleTest, abseil, zlib, libpng, freetype, sqlite3 and
zstd installed, and a first configure downloads Aurora's prebuilt Dawn package, imgui and Tracy into `build/`.

The build makes the level 3 game module in `build/linux-x86_64/modules-o3` (`MODULES=3` in `scripts/build-linux.sh`);
`MODULES="0 3"` also makes the level 0 module in `build/linux-x86_64/modules`, and `MODULES=0` only that one, for a
faster first build. Level 3 runs several times faster and gives the same results in every mode, the shadow comparison
included. The runner takes level 3, or level 0 with a note when no level 3 module was built, and prints the level the
module's build manifest records. A level 3 module recorded by an earlier build is still taken after a later `MODULES=0`
build. `--module` overrides the choice. A checkout built before the split has its level 3 module in `modules`: run the
build once more.

## Running

```sh
build/linux-x86_64/native/thawmere-native [--game <extracted dir>] [--module <g*_recomp.so>] \
  [--map FILE] [--verified-map FILE] [--ax-layout FILE] [--kpad-layout FILE] [--limit N]
```

| Option | Effect |
|---|---|
| `--game <dir>` | The extracted game files (see the files table below) |
| `--module <file>` | The recompiled module to run; overrides the choice the build recorded |
| `--map FILE` | The symbol map |
| `--verified-map FILE` | The verified map, which overrides the symbol map |
| `--ax-layout FILE` | The audio layout descriptor |
| `--kpad-layout FILE` | The controller tuning layout |
| `--limit N` | Dispatch limit after which the run stops (default 200000000); giving it also rules out a play session (see `THAWMERE_NAND`) |

The run is headless unless `THAWMERE_GX=aurora` is set, and prints a report when it stops: stop reason, call stack and
every hardware register access by device.

### Files the runner reads

Without options the runner takes these. `<disc ID>` is the game's disc ID.

| File | Default | Option | Notes |
|---|---|---|---|
| Game files | `private/extracted/` | `--game` | The extracted game |
| Module | The one the build recorded (level 3, or level 0 with a note when no level 3 module was built) | `--module` | See Setup |
| Symbol map | `private/maps/<disc ID>.map` | `--map` | `address size name` per line, built on your machine with `tools/sdk_symbols` |
| Verified map | `private/maps/<disc ID>.verified.map` | `--verified-map` | Same format; overrides the symbol map |
| Audio layout descriptor | `private/maps/<disc ID>.ax-layout` | `--ax-layout` | Required: when it is missing, a check of the native audio library fails or the native AI library cannot start, the runner stops with exit code 2 and the reason |
| Graphics layout descriptor | `private/maps/<disc ID>.gx-layout` | none | Required with `THAWMERE_GX=shadow`, and with `THAWMERE_GX=aurora` when `THAWMERE_GX_BYNAME=1`; the other modes read only its `bp_sent_not` offset and run without it, with a report line |
| Controller tuning layout | `private/maps/<disc ID>.kpad-layout` | `--kpad-layout` | Read when the controller library starts; format below |

### Controller tuning layout

The file has one line per number, `label = map name, type` (blanks around tokens ignored, `#` starts a comment).

| Label | Number | Type |
|---|---|---|
| `F1` | Acc vertical follow rate | `f32` |
| `N1`, `N2` | Nunchuk stick dead zone and upper bound | `s32` |
| `C1`, `C2` | Classic sticks | `s32` |
| `T1`, `T2` | Classic triggers | `s32` |
| `L1`, `L2` | Remote and Nunchuk acceleration limit per axis in g | `f32` |

- The map name must be a row of the verified map with size 4 inside guest memory.
- The numbers are read when the game's controller library starts.
- A number that cannot be read uses a generic value. Causes: file missing, line missing or invalid, wrong type, name
  not in the verified map, size not 4, outside guest memory, a value that is not finite, a follow rate outside 0 to 1,
  a limit not above 0, a negative dead zone or an upper bound not above its dead zone.
- A dead zone and its upper bound always fall back together.
- Generic values: follow rate 0.125, no dead zones, upper bounds the full width of each raw field (127, 32767, 255), no
  acceleration limit.
- Each fallback is reported with its reason, never with a value, followed by how many of the nine came from the game's
  data; the end-of-run report repeats that count and names any number whose bytes changed since. The run always goes on.

## Settings

Environment variables. Rows are grouped by area; the Details section after the tables holds the long ones.

### Conventions

- A number in a controller setting (`THAWMERE_WPAD_*`, `THAWMERE_KPAD_DUMP`) is plain decimal digits: a blank, a sign
  or anything after the number makes the value invalid, which is reported and the default used.
  `THAWMERE_WPAD_REST` states its own format.
- `THAWMERE_RVLAX_DUMP`, `THAWMERE_WPAD_STAGE1` and `THAWMERE_GX_BYNAME` are switches: `1` is on; unset or `0` is off
  (for `THAWMERE_WPAD_STAGE1` also empty); any other value is reported and off is used.
- `THAWMERE_GX`, `THAWMERE_ASPECT`, `THAWMERE_PACE` and `THAWMERE_RES` list their values: any other value is reported
  and the default is used.
- A file named by `THAWMERE_AUDIO_SINK_FILE`, `THAWMERE_AXPROBE` or `THAWMERE_KPADPROBE` must lie inside `private/`.
  The two probes take arena memory, so they are not for baseline runs.
- Measuring build means `THAWMERE_WPAD_STAGE1=1`: `THAWMERE_WPAD_REST`, `THAWMERE_KPAD_DUMP`, `THAWMERE_KPADPROBE` and
  `THAWMERE_KPADPROBE_CASES` are reported as ignored without it.

### Diagnostics

| Variable | Values | Effect |
|---|---|---|
| `THAWMERE_TRACE` | `<n>` | Prints the first `n` hardware register accesses and instructions run outside the module |
| `THAWMERE_CALLS` | `1` | Lists the distinct call targets, marking replaced ones |
| `THAWMERE_CALLS_RANGE` | `<lo-hi>` | Limits the range of `THAWMERE_CALLS` |
| `THAWMERE_TAIL` | `<n>` | Prints the last `n` call targets before the stop |
| `THAWMERE_WATCH` | `<addr,...>` | Prints arguments and call stack on entry to each address |
| `THAWMERE_SKIP` | `<addr,...>` | Makes each address return 0 instead of running |
| `THAWMERE_PEEK` | `<addr,...>` | Prints the memory word at each address when the run ends |
| `THAWMERE_DVD` | `<any value>` | Logs each disc read when the variable is set |

### Saves

| Variable | Values | Effect |
|---|---|---|
| `THAWMERE_NAND` | `<dir>` | Folder that holds the console's save storage (the native NAND library); see Details |
| `THAWMERE_NAND_LOG` | `1` | Adds one line per call with its arguments and result, and the folder's path |

### Audio

| Variable | Values | Effect |
|---|---|---|
| `THAWMERE_RVLAX_POISON` | `links\|internal\|all` | Fills the library's private words with a marker, to find reads of state it should not need |
| `THAWMERE_RVLAX_DUMP` | `1` | After the native audio library's report, prints the state it keeps on the host side (depop values and each owned voice's processing record), to compare two runs where guest memory cannot show a difference |
| `THAWMERE_AUDIO_SINK_FILE` | `<file>` | Writes the library's output as a 32 kHz 16-bit stereo WAV |
| `THAWMERE_AXPROBE` | `<file>` | Measures the audio voice setters: calls them many times on scratch memory with made-up arguments and writes what changed (and the coefficient helper over all inputs); the replaced setters run natively, so its output is compared with one saved from the game's own setters |

### Controller

| Variable | Values | Effect |
|---|---|---|
| `THAWMERE_PAD` | `<retrace:mask,...>` | Scripted controller for testing; the controller library is native by default; see Details |
| `THAWMERE_WPAD_STAGE1` | `1` | Measuring build of the native controller library; see Details |
| `THAWMERE_WPAD_LOG` | `1` | The first 64 calls of each replaced function, with arguments and result, on stderr, and each change of the scripted controller's buttons |
| `THAWMERE_WPAD_RATE` | `<n>`, 60 to 400 | Samples per second (default 100) |
| `THAWMERE_WPAD_STATUS` | `<n>`, 0 to 255 | The library status reported after its init (default 3) |
| `THAWMERE_WPAD_DEVICE` | `0`, `1` or `2` | What the scripted controller reports: 0 Wii Remote alone, 1 with a Nunchuk (default), 2 with a Classic Controller |
| `THAWMERE_WPAD_REST` | `<x,y,z>` | Measuring build: the scripted controller's acceleration at rest, three raw counts separated by commas, each with an optional leading `-` and below 512 in size, no blanks (default 0,0,100: lying flat) |
| `THAWMERE_KPAD_LOG` | `1` | One stderr line for each of the game's controller-setup calls (pointer parameters, revise and aiming modes, init); with native KPAD also each read record with a press or release |
| `THAWMERE_KPAD_DUMP` | `<n>`, up to 100000 | Measuring build: prints every field of the records of the first `n` reads of the game that return records |
| `THAWMERE_KPADPROBE` | `<file>` | Measuring build: feeds made-up raw samples to the game's own KPAD once and writes the records it returns; see Details |
| `THAWMERE_KPADPROBE_CASES` | `stage1\|values\|stage2` | With `THAWMERE_KPADPROBE`: which experiments run (default `stage1`); any other value is reported and `stage1` used; see Details |

### Graphics

| Variable | Values | Effect |
|---|---|---|
| `THAWMERE_GX` | `aurora\|shadow` | `aurora` opens a window and renders with Aurora; `shadow` stays headless and compares with Aurora's graphics API; any other value is reported and the run stays headless; see Details |
| `THAWMERE_GX_BYNAME` | `1` | Replaces the game's graphics functions named in the layout by Aurora's graphics API (`aurora`), or checks that against the game (`shadow`); see Details |
| `THAWMERE_GX_OMIT` | `<name,...>` | With `THAWMERE_GX=shadow`: leaves these hooks out (a name that is not a hook is reported); `GXInit` cannot be left out |
| `THAWMERE_GX_DUMP_AT` | `<n>` | With `THAWMERE_GX=shadow`: prints both command streams and the differing compare points from compare point `n` - 3; a value that is not a number is reported and ignored |
| `THAWMERE_GX_DUMP_COUNT` | `<n>`, at most 1000000 | With `THAWMERE_GX=shadow`: number of calls printed after `THAWMERE_GX_DUMP_AT` (default 60); an invalid value is reported and 60 is used, a larger one is reported and 1000000 is used |
| `THAWMERE_GX_BACKEND` | `auto\|vulkan\|opengl\|null` | Aurora backend (default `auto`); anything else falls back to `auto` |
| `THAWMERE_GX_SHOTS` | `<n,...>` | Saves the frames shown at these retraces as PNG files in `private/shots/` (create the folder first); a file holds the rendered picture at its render size, so with `THAWMERE_RES` other than `auto` it is not stretched to the aspect ratio |
| `THAWMERE_GX_DUMP` | `<n>` | Writes the graphics command bytes of the frame shown at retrace `n` to `private/shots/` |
| `THAWMERE_ASPECT` | `16:9\|4:3` | The console's aspect setting reported to the game (default `16:9`); with `THAWMERE_GX=aurora` the picture keeps this aspect ratio, centred in the window |
| `THAWMERE_RES` | `auto`, `native`, `2x` to `8x`, `480p` to `3840p` | Render size with `THAWMERE_GX=aurora` (default `auto`, the window's size): `native` is the game's own 640x480, `2x` to `8x` are multiples of native (`1x` is native), `480p` to `3840p` are a line count, such as `1080p`; the picture is then scaled to the window |

### Pacing

| Variable | Values | Effect |
|---|---|---|
| `THAWMERE_PACE` | `0\|1` | With `THAWMERE_GX=aurora`: keeps each retrace from running ahead of the wall clock (default `1`); see Details |

### Details

**`THAWMERE_NAND`**

- NAND path `/a/b` is `<dir>/a/b`; the game's own files live under `title/00010000/<the disc ID's first four characters
  as lowercase hex>/data`, made at the first init.
- `<dir>` is an existing folder, absolute or relative to the start directory. Set but empty, or not an existing
  folder: the run starts and every NAND call but `NANDInit` fails (no fallback).
- Unset: in a play session (`THAWMERE_GX=aurora`, no `--limit`, `THAWMERE_PAD` not set at all)
  `$XDG_DATA_HOME/Thawmere/nand` when `XDG_DATA_HOME` is absolute, else `~/.local/share/Thawmere/nand` (made with mode
  0700 when missing); any other run gets no saves.
- Writes are allowed only inside the game's own folder; the start line says where the folder came from, never its path.

**`THAWMERE_PAD`**

- Controller 1 connects when the game registers its controller-1 connect callback as a Wii Remote with a Nunchuk
  attached and, from each listed retrace (decimal, strictly increasing, at most 64 steps), holds the buttons of the
  hexadecimal mask (no `0x`). An invalid script is reported and no controller is connected.
- The controller library is native by default: the KPAD entry points the game calls (init, read, connect callback,
  pointer parameters, aiming and revise modes) and the WPAD and Balance Board entry points are all replaced by name with
  native code, and no game code of these libraries runs after start-up.
- The controller lies flat with the pointer off screen; at a connect the pointer is turned on one retrace later and the
  data format of the device is set then, after which a stretch of records (the samples of one retrace) reports the
  format change.
- The tuning numbers come from the controller tuning layout at the first init (a fallback is reported, never a value).
- The KPAD, WPAD and Balance Board names must be rows of the private map and the KPAD names rows of the verified map,
  else the run stops with exit 2.
- The report adds per-channel lines (samples queued, reads, records, format records, discarded samples, reads with a
  press, pointer-valid records), the tuning count and any number changed since the init, revise mode values other than
  0 and 1 (treated as 0) with their call counts, pointer requests refused, retried and superseded, and call counts.

**`THAWMERE_WPAD_STAGE1`**

- A measuring build of the native controller library, the alternative to the native one: the WPAD and Balance Board
  entry points are replaced by name with native code while the game's own KPAD still runs on top.
- The `THAWMERE_PAD` controller connects when the game's KPAD registration of its connect callback returns and is
  sampled 100 times a second of emulated time.
- Needs every name in the private map, else the run stops with exit 2.
- Without it the native controller library runs (see `THAWMERE_PAD`).

**`THAWMERE_KPADPROBE`**

- Feeds made-up raw samples to the game's own KPAD once, when the game reads again after its first read that returned a
  record, calls its read on scratch memory and writes the records it returns.
- The cases that need the game's own pos parameter pair use the pair (and the revise mode, if any) the game set before,
  and are skipped when it set no pair.
- At its end the probe sets the pair and the revise mode again, each only when the game set it, so one the game never
  set stays at the probe's last value:
  - with `KPADInit` in the map KPAD is left re-initialised with revise mode 0 and the pair 0 and 1, and in aiming mode
    when `KPADEnableAimingMode` is in the map;
  - without `KPADInit` the pair is left at 0 and 1, and the revise mode at 1 when the game set a pair but no mode
    (otherwise the probe does not change the mode).
- `THAWMERE_KPADPROBE_CASES`:
  - `stage1` (default): the experiments above.
  - `values`: writes only the tuning numbers read (values included: the file must lie inside `private/`).
  - `stage2`: writes the numbers, runs a pointer-smoothing case on the first channel among 3, 1, 2 and 0 whose reads
    return records, at the return of the game's first controller-library start (before the game's own set-up calls),
    and at the probe point stick, trigger, acceleration-limit and acc vertical cases whose inputs follow from the
    numbers read; every record is written with the raw input of its sample.

**`THAWMERE_GX`**

- `aurora`: opens a window and renders the game's graphics commands with Aurora; a frame is shown at each display
  copy; closing the window stops the run; Aurora keeps its shader and pipeline caches in `~/.local/share/Thawmere/`.
- `shadow`: stays headless and compares the registers of the game's command stream with the ones Aurora's graphics API
  produces for the same calls (hooks only for names on the verified list; needs the graphics layout descriptor),
  compares each texture copy field by field (Aurora's copy gets a destination of the size the copy writes), sorts the
  game's CP vertex descriptor and attribute-format writes by where their pipe store was made, and also parses each
  call's game stream after its first draw (the sort uses the program counter the module sets before each load and
  store).

**`THAWMERE_GX_BYNAME`**

- Off when unset or `0`; any other value is reported and the mode stays off; without `THAWMERE_GX=aurora` or `shadow`
  it is reported and ignored.
- With `THAWMERE_GX=aurora`: the functions in the layout's `byname_replace` list are replaced by Aurora's graphics API
  (the game's function does not run; its bytes come from Aurora, in program order with the game's other command
  bytes).
  - Aurora's own graphics set-up runs before the game's.
  - A replaced `GXBegin` is closed after the game's last vertex byte, counted with the vertex size the CP vertex
    registers decoded from the bytes sent to Aurora give (Aurora's API size is kept as a cross-check count).
  - A replaced `GXCopyTex` gives Aurora a destination of the size the copy writes (the copy source, halved with the box
    filter), not the declared destination size.
  - A replaced `GXGetProjectionv` answers from Aurora's projection.
  - The layout's `dirty_state` word and `dirty_vat` byte are watched where the game's code would send the dirty state,
    and the report counts each time one is found set.
  - A colour-index texture loaded by a replaced function gets the TLUT register the game would send, read from the
    layout's TLUT region keys (Aurora's own when they are absent or the game installed another region callback).
  - `GXInit` is hooked in every graphics mode: its hook starts Aurora's state, and the by-name mode refuses to start
    without it.
  - It also replaces the graphics synchronisation and FIFO functions (FIFO set-up, save and status, break point, draw
    sync, draw done, abort) with native ones that treat every command as consumed once Aurora has it, registers none
    of the headless stand-ins for them, and sends the write-gather pipe's bytes only to Aurora (no FIFO registers, no
    copy in memory); it refuses to start when the layout lacks the six FIFO object keys, when `GXBegin` or
    `GXCallDisplayList` ends up not replaced, or when one of these functions cannot be hooked.
  - It also hooks the video functions: each configured render mode's embedded frame buffer size goes to Aurora while
    the game's `VIConfigure` still runs; instead of reading video registers, the next-field and current-line getters
    answer from the native retrace tick and the scan-mode getter from the last configured render mode; the tick, as in
    the other modes, starts when the game's `VIInit` returns. It refuses to start when the layout lacks the three
    render mode keys, when the map lacks the retrace state the tick needs, or when `VIInit`, `VIConfigure` or one of
    the three getters cannot be hooked (the game's other video functions still run, and their register writes and the
    A/V encoder set-up are ignored and reported).
- With `THAWMERE_GX=shadow`: the by-name check, which compares that command stream with the game's at draws and
  display-list calls, each texture copy field by field (source, destination, format, size, clear; display copies are
  counted), each replaced `GXBegin`'s vertex byte count with the game's, sorts the game's CP vertex descriptor and
  attribute-format writes, before and after a call's first draw, by where their pipe store was made (inside or outside
  the graphics library, or in a display list), and counts pipe stores made from inside replaced functions (both
  by-name modes count these; this count and the sort use the program counter the module sets before each load and
  store).
- A malformed `byname_replace`, `bp_sent_not`, `dirty_state` or `dirty_vat` key, a TLUT region key set that is
  incomplete or puts `tlut_region_register` past `tlut_region_size`, a FIFO object key set that is incomplete or puts a
  word outside `fifo_object_size`, or a render mode key set that is incomplete or misaligned, in the layout stops
  `THAWMERE_GX=shadow` from starting, and `THAWMERE_GX=aurora` when `THAWMERE_GX_BYNAME=1`, which also refuses a
  `byname_replace` naming `GXBegin` without `dirty_state`.

**`THAWMERE_PACE`**

- `1` (default; also when unset or empty) keeps each retrace from running ahead of the wall clock (60000/1001 Hz), so
  sound and picture are never faster than the console; a run that falls more than 250 ms behind carries on from where
  it is instead of hurrying; while more than 200 ms of live sound is queued, each new block waits for the queue for at
  most 50 ms and is then queued anyway.
- `0` runs as fast as it can and drops sound blocks while more than 500 ms is queued.
- Without `THAWMERE_GX=aurora` the variable is reported and ignored.
- The run's report counts the waits, the restarts and what the live sound dropped or found empty.
- Use `SDL_AUDIO_DRIVER=dummy` for a silent window run.

## License

GPL-3.0-or-later (see `LICENSE`), matching ModernGekko and DolRecomp.
