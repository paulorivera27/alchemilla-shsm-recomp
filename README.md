# Thawmere

A personal, private static recompilation of a Wii game. DolRecomp translates the game's PowerPC code to C, and
that C is compiled to a native x86-64 library on your own machine. A native runner replaces the Wii SDK
functions that would reach hardware or the IOS coprocessor.

Status: early. The headless runner starts the recompiled game, reads the disc files, runs the retrace clock and the
audio period and plays the opening movies. Graphics through Aurora are opt-in and unfinished (`THAWMERE_GX=aurora`):
the title screen and, with a scripted button press (`THAWMERE_PAD`), the first menu render, at the console's aspect
ratio and a chosen render size. There is no save support. In the window mode the keyboard, the mouse and SDL gamepads
drive the controller library through a bindings file (the gamepad layout and most of the gestures are not yet checked in play);
a real Wii Remote is not supported. Audio runs through a native audio library that needs a private layout descriptor;
its samples go to a WAV file on request and, in the window mode, to the default playback device through SDL. Headless
runs are silent. There is no audio DSP: the OS start-up that would boot it is replaced by a native function that does
nothing.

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
| `launcher/` | The launcher: a window for the settings, the save backups and starting the game |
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

The runner links Aurora, so the build needs SDL3, libxxhash, GoogleTest, abseil, zlib, zlib-ng, libpng, freetype, sqlite3
and zstd installed, and a first configure downloads Aurora's prebuilt Dawn package, imgui, RmlUi and Tracy into `build/`.

The build makes the level 3 game module in `build/linux-x86_64/modules-o3` (`MODULES=3` in `scripts/build-linux.sh`);
`MODULES="0 3"` also makes the level 0 module in `build/linux-x86_64/modules`, and `MODULES=0` only that one, for a
faster first build. Level 3 runs several times faster and gives the same results in every mode, the shadow comparison
included. The runner takes level 3, or level 0 with a note when no level 3 module was built, and prints the level the
module's build manifest records. A level 3 module recorded by an earlier build is still taken after a later `MODULES=0`
build. `--module` overrides the choice. A checkout built before the split has its level 3 module in `modules`: run the
build once more.

The level 3 module can be optimised with a profile of the game running (about 8.5% less main-thread CPU time in the
scenes measured; the time per frame without pacing changed by 2% or less). The profile comes from your copy of the
game, so it is made on your machine and stays in `private/pgo/`:

```sh
scripts/build-linux.sh             # builds the tools the next step needs
scripts/module-profile.sh make     # instrumented build, training runs, profile
scripts/build-linux.sh             # builds the module with the profile
```

`module-profile.sh make` runs `private/pgo/train.sh`, which you write: a shell script that starts the runner with
`--module "$MODULE"` one or more times over typical play (for example with `--retraces N` and `THAWMERE_PAD`) and lets
every run end by itself. It must return 0; a run stopped by `--retraces` or `--limit` exits with 1, so check its `stop
reason` line instead. Later builds use the profile while the game, the recompiler and its settings, the compiler and
`MARCH` stay the same. Without a matching profile the build makes the module without one and prints why. `PGO=0`
ignores the profile.

## Launcher

```sh
build/linux-x86_64/launcher/thawmere-launcher
```

It starts the runner with the variables of the settings you changed. The game boots as from the disc and runs behind the
pages Play, Display, Graphics, Audio, Controls, System and Saves, without input, until you choose Play; the launcher
loads a save state only when you choose one on the Saves page (it drops `THAWMERE_STATE_LOAD`). The pages work with the
mouse, the keyboard (arrow keys, Enter, Escape, Page Up and Page Down) and a gamepad (directional pad or left stick,
lower button, right button, shoulder buttons). Up and down go from line to line, left and right from button to button in
a line, and Tab visits every button. "Quit the game" ends the launcher too.

Without the game's files the same window shows the pages alone, with the import of the disc image on the Play page. Once
the files are there, the game starts behind the pages in that window. Settings changed meanwhile count for it, except
window size, graphics API and texture filtering, whose rows say that they count from the next start. "Quit", or closing
the window, stops a running import.

The launcher opens a window of its own, with the same pages, when more than the disc is missing, when the disc is
missing and this computer has maps or compiled games of several, or when the game ended with a problem: the Play page
then lists all that is missing instead of the Play button, or shows the last error lines. `--window` opens it at once.
It hides while a game started from there runs, and closes with it when nothing went wrong. `--runner FILE` starts
another build of the runner.

- **Disc image:** without the game's files, the Play page offers the first disc image in `private/` and "Select disc
  image" for any other (`.rvz`, `.wia`, `.iso`, `.wbfs`, `.ciso`, `.gcz`, `.nfs`). It checks that the disc is the game and
  the region this computer has maps or a compiled game for, that 4.8 GB are free, and then copies the files with
  `scripts/extract-disc.sh`, which downloads `nodtool` the first time. A cancelled or failed copy is removed and leaves
  earlier files as they were. The script's output is in `$XDG_STATE_HOME/Thawmere/disc.log`. Not checked: the
  revision of the disc; and on a computer without any maps or compiled game, any disc is taken. A disc image alone is not
  enough on another computer: the compiled game is built from it with `scripts/build-linux.sh`, and the maps in
  `private/maps` are not part of the disc or of this repository.
- **Letters and sound of your own game:** when `private/maps` has the files `<disc ID>.font-layout` and
  `<disc ID>.sound-layout`, the pages show the letters of your extracted game, and the end of an import plays one of its
  sounds while frost grows over the window and the texts change to those letters. Both are read into memory at each
  start; nothing of them is written to disk or part of this repository. The two layout files are not part of it either;
  without them the pages keep their usual font and stay silent. `launcher/disc_data.hpp`,
  `launcher/disc_font.hpp` and `launcher/disc_sound.hpp` describe them.
- **Menu in the game:** Escape or a gamepad's Guide button pauses the game and shows the same pages over it; Resume,
  Escape, Guide or the gamepad's right button go on with the game. Display mode, VSync, the FPS counter, render size,
  output scaling, field of view, shadow resolution, multisampling, anti-aliasing, sharpening, gamma, film grain, the
  texture pack and the volume change at once. The other settings of the game are saved and count from its next start,
  which their rows say; "Restart the game" on their page does that. Those of the Saves page count when the game ends.
  F11 also changes the display mode shown there, which is saved with the next change. "Restore" on the Saves page closes
  the game, puts the copy back and starts the game again; "Back up now" is only in the launcher's own window
  (`--window`). The launcher switches the menu on with `THAWMERE_MENU=start` (`1` from its own window), unless that
  variable is already set.
- **Save states:** the Saves page lists the slots with the time of each state, and the state a slot held before
  ("Slot 1, before"). Load goes on from a state: in the game, from the pages before you choose Play, and in the
  launcher's own window, which starts the game for it. Delete removes its file. Save is there once you play, for each of
  the nine slots. In the game, saving or loading a slot makes it the current one for F5 and F8; loading a state from
  before does not. See "Save states" below.
- **Controls:** the page changes the profiles `keyboard` and `gamepad` of the bindings file (`THAWMERE_INPUT`, else
  `input.ini`; see "Bindings file"), and a running game takes a change at once. "Motions on the back" and
  "Tilt on the back" are arrangements for a gamepad whose back buttons act as the stick clicks; the page says what they
  do. The two lists name what each button does; select
  a line to change, add or remove its button, and a button in use offers a swap. On a gamepad a button pressed with the
  motion button held becomes a pair. Pointer: Automatic, Gamepad only (`pointer = none` for the keyboard profile) or
  Mouse only (the same for the gamepad profile). Only the lines of a change are written; the rest of the file stays, and
  a value equal to the default has no line. A profile with another device or extension can only be changed in the file.
- Each setting of the other pages stands for one variable of the tables below. A variable that is already set in the
  environment wins and is shown as such. A setting you never changed sets no variable, so the runner's default counts.
- The settings are in `$XDG_CONFIG_HOME/Thawmere/settings.ini` (else `~/.config/Thawmere/settings.ini`). A value that is
  not valid is reported on stderr and the default used. The controller bindings stay in `input.ini`.
- The presets of the Graphics page set the render size, the output scaling and the texture filtering, nothing else,
  except that Original also switches multisampling, anti-aliasing, sharpening and the texture pack off, sets the shadow
  resolution to automatic, shows all of the film grain and sets the field of view back to 100: Original 480p, smooth,
  4x; Standard (the default) 1080p, smooth, 16x; High 1440p, area, 16x; Ultra 2160p, area, 16x.
- **Texture pack:** with the option on, pictures in the folder `$XDG_DATA_HOME/Thawmere/textures` (else
  `~/.local/share/Thawmere/textures`, made the first time) are shown in place of the game's own textures. Subfolders and
  links to folders count too. The files are PNG or DDS and have the names Dolphin gives its texture dumps,
  `tex1_<width>x<height>_<hash>_<format>`, with `_m` after the size or not, and for a texture with a palette a second
  hash before the format; the size is that of the original, the picture can be larger. The smaller versions of a texture
  for surfaces far away are in the same DDS file or in files with `_mip1`, `_mip2` and so on after the name; without
  them a large picture can flicker in the distance. The files are read while the game runs: until one is ready the
  original is shown. Where a file cannot be used the original stays, and up to 20 such files are reported on stderr. The
  textures of a scene must fit in the memory of the graphics card. Switching the option off and on reads the folder
  again. Textures the game draws itself while it runs, and movies, stay as they are. The game reads parts of its picture
  back, so with other textures small random things, such as where a snowflake is, can differ. No pack is part of this
  repository.
- The runner's output goes to `$XDG_STATE_HOME/Thawmere/game.log` (else `~/.local/state/Thawmere/game.log`); the log of
  the run before is kept as `game.log.previous`.
- **Backups:** the game's save folder is copied before the game starts and after it closes, unless it has not changed
  since the newest copy. The copies are in the folder `backups` beside the save storage (see `THAWMERE_NAND`), by default
  `~/.local/share/Thawmere/backups`, with names in UTC. The 10 newest automatic copies are kept (the number is a setting);
  copies made with "Back up now" are never removed. A copy is compared with the save before it gets its name; a save that
  cannot be read makes no copy and removes none. Restoring first copies the present save and then replaces it in one
  step, and is refused while the runner runs or another program has the save storage open. A runner started from a terminal makes no backups.

## Running

```sh
build/linux-x86_64/native/thawmere-native [--game <extracted dir>] [--module <g*_recomp.so>] \
  [--map FILE] [--verified-map FILE] [--ax-layout FILE] [--kpad-layout FILE] \
  [--mesh-layout FILE] [--limit N] [--retraces N]
```

| Option | Effect |
|---|---|
| `--game <dir>` | The extracted game files (see the files table below) |
| `--module <file>` | The recompiled module to run; overrides the choice the build recorded |
| `--map FILE` | The symbol map |
| `--verified-map FILE` | The verified map, which overrides the symbol map |
| `--ax-layout FILE` | The audio layout descriptor |
| `--kpad-layout FILE` | The controller tuning layout |
| `--mesh-layout FILE` | The mesh layout |
| `--limit N` | Dispatch limit after which the run stops (default 200000000; none in a play session, which a window run with `THAWMERE_NAND` set also is when nothing else rules it out); giving it also rules out a play session (see `THAWMERE_NAND`) |
| `--retraces N` | Stops the run at the N-th signalled retrace, so runs of different module builds end at the same retrace; without `--limit` there is then no dispatch limit. Giving it also rules out a play session (see `THAWMERE_NAND`) |

The run is headless unless `THAWMERE_GX=aurora` is set, and prints a report when it stops: stop reason, call stack and
every hardware register access by device. Ctrl-C, `SIGTERM` and `SIGHUP` (a closed terminal) stop the run and print the
report, and so does closing the window. A game that switches the console off or restarts it ends the run the same way,
with that as the stop reason. The exit status is 0 when one of these ended the run or the game went idle with nothing
pending; every other stop gives 1, and a run that could not start 1 or 2.

The symbol map must name `__OSInitSTM`, `OSSetResetCallback`, `OSSetPowerCallback`, `__OSSetVIForceDimming`,
`__OSUnRegisterStateEvent`, `__OSShutdownToSBY` and `__OSHotReset` (the verified map may supply them); the runner does not
start without them.

A window run while trying things out, with the bindings file kept inside `private/` so that nothing is written to your
own configuration:

```sh
THAWMERE_GX=aurora THAWMERE_INPUT=private/input.ini build/linux-x86_64/native/thawmere-native
```

Without `THAWMERE_INPUT` the bindings file is read from, and on the first start written to, your configuration folder.

### Files the runner reads

Without options the runner takes these. `<disc ID>` is the game's disc ID.

| File | Default | Option | Notes |
|---|---|---|---|
| Game files | `private/extracted/` | `--game` | The extracted game |
| Module | The one the build recorded (level 3, or level 0 with a note when no level 3 module was built) | `--module` | See Setup |
| Symbol map | `private/maps/<disc ID>.map` | `--map` | `address size name` per line, built on your machine with `tools/sdk_symbols` |
| Verified map | `private/maps/<disc ID>.verified.map` | `--verified-map` | Same format; overrides the symbol map |
| Audio layout descriptor | `private/maps/<disc ID>.ax-layout` | `--ax-layout` | Required: when it is missing, a check of the native audio library fails or the native AI library cannot start, the runner stops with exit code 2 and the reason |
| Graphics layout descriptor | `private/maps/<disc ID>.gx-layout` | none | Required with `THAWMERE_GX=shadow` and with `THAWMERE_GX=aurora` (the native video library needs its three render mode keys, and the by-name mode more); the headless run does not read it |
| Controller tuning layout | `private/maps/<disc ID>.kpad-layout` | `--kpad-layout` | Read when the controller library starts; format below |
| Mesh layout | `private/maps/<disc ID>.mesh-layout` | `--mesh-layout` | Needed for native vertex skinning; without a valid one the game skins its meshes and the report says why; format below |
| Skip intro list | `private/maps/<disc ID>.skip-intro` | none | Read with `THAWMERE_SKIP_INTRO=1`; format below |

### Skip intro list

`THAWMERE_SKIP_INTRO` changes a few words of the loaded game before it starts. Each line is `address expected value`,
in hexadecimal; `#` starts a comment. Every address must be a multiple of 4 in main memory (MEM1) and hold its expected
word. On any fault nothing is changed, the intro stays, and stderr names the line.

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

### Mesh layout

The file has one line per number, `label = number` (decimal, or hexadecimal with `0x`; `#` starts a comment). Every
label must appear exactly once.

| Label | Number |
|---|---|
| `skin_weights`, `skin_indices` | Offsets in the skin structure of the pointers to the weights and to the matrix indices |
| `streams_out_positions`, `streams_out_normals`, `streams_in_positions`, `streams_in_normals` | Offsets in the streams structure of the four vertex pointers |
| `streams_position_size`, `streams_normal_size`, `streams_normal_gap`, `streams_count` | Offsets in the streams structure of the component sizes, the extra bytes between normals and the vertex count |
| `gqr_weights`, `gqr_positions`, `gqr_normals` | Quantisation register values a skin call must have to run natively |

- The register values must describe the formats the native code implements: weights as unsigned bytes with scale 7
  (value / 128), positions and normals as floats. They are compared with the registers, not checked themselves.
- Offsets are in bytes: multiples of 4 below 4096, no two alike in one structure.
- Any fault leaves all skinning to the game; the report names the line or label, never a value. Matrix products and
  point transforms need no layout.

## Settings

Environment variables. Rows are grouped by area; the Details section after the tables holds the long ones.

### Conventions

- A number in a controller setting (`THAWMERE_WPAD_*`, `THAWMERE_KPAD_DUMP`) is plain decimal digits: a blank, a sign
  or anything after the number makes the value invalid, which is reported and the default used.
  `THAWMERE_WPAD_REST` states its own format.
- `THAWMERE_RVLAX_DUMP`, `THAWMERE_WPAD_STAGE1`, `THAWMERE_SC_LOG`, `THAWMERE_VI_LOG` and
  `THAWMERE_INPUT_LOG` are switches: `1` is on;
  unset or `0` is off (for `THAWMERE_WPAD_STAGE1` also empty); any other value is reported and off is used.
  `THAWMERE_GX_BYNAME` is a switch whose default depends on the mode (see Details).
- `THAWMERE_GX`, `THAWMERE_ASPECT`, `THAWMERE_PICTURE_WIDTH`, `THAWMERE_PACE`, `THAWMERE_RES` and the settings of the
  Window table, `THAWMERE_ANISOTROPY`, `THAWMERE_SCALING`, `THAWMERE_FOV`, `THAWMERE_SHADOWS`, `THAWMERE_MSAA`,
  `THAWMERE_ANTIALIASING`, `THAWMERE_SHARPENING`, `THAWMERE_GAMMA`, `THAWMERE_FILM_GRAIN`, `THAWMERE_TEXTURES`,
  `THAWMERE_TEXTURE_DUMPS`, `THAWMERE_VOLUME`, `THAWMERE_SKIP_INTRO` and `THAWMERE_MENU` list their values: any other
  value is reported and the default is used.
- `THAWMERE_LANGUAGE`, `THAWMERE_SOUND` and `THAWMERE_SCREENSAVER` take one of their listed words exactly, in lower
  case: any other value is reported and ignored, so the stored setting (see Details, `SYSCONF`) is used if it holds a
  valid one, else the default.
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
| `THAWMERE_SC_LOG` | `1` | Adds one line per call of the console settings library with its arguments and answer; the Bluetooth device arrays log only their size and result |

### Save states

A save state keeps the whole moment of a run, so the game can be resumed there at any time, also by a rebuilt runner or
at another render size. In the window F5 saves to the current slot, F8 loads it and F6 goes to the next slot (1 to 9); a
line in the bottom left corner tells what happened. The Saves page of the menu does the same with a list. A save keeps
the state the slot held before as `<game ID>-<slot>-before.state`; to go back to it, load it on the Saves page or name
it in `THAWMERE_STATE_LOAD`. These keys never reach the controller bindings.

| Variable | Values | Effect |
|---|---|---|
| `THAWMERE_STATE_LOAD` | `<file>` | Goes on from this state as soon as the game has started its libraries; gives up after 7200 frames (two minutes) |
| `THAWMERE_STATE_SAVE` | `<retrace>:<file>` | Saves a state at the first quiet moment from that retrace on |

The files are `$XDG_DATA_HOME/Thawmere/states/<game ID>-<slot>.state` (else under `~/.local/share`). They hold the
console's memory, which is the game's own data: never share them. A state does not hold the game's save files, which
stay as they are when one is loaded. The parts of the picture the game keeps from earlier frames are not in a state
either; the game draws them again.

A state is taken between two frames when nothing is under way that it cannot hold (an open save file, data being
unpacked); the key waits up to ten seconds for that and then says what was in the way. A state fits runs of the same
mode: one saved in the window does not load without it. A state written by a runner whose saved values have changed
since is refused, and the game goes on from where it was. The file is checked against damage, not against tampering:
load only your own states.

### Window

These need `THAWMERE_GX=aurora`. Each is independent of the others and of the render size, the aspect ratio and the
picture width.

| Variable | Values | Effect |
|---|---|---|
| `THAWMERE_DISPLAY` | `windowed\|fullscreen` | How the window starts (default `windowed`); `fullscreen` covers the desktop at its own resolution. F11 switches between the two at any time and is kept for this: like F9 it never reaches the controller bindings |
| `THAWMERE_WINDOW` | `<width>x<height>`, `640x480` to `7680x4320` | The size the window starts with (default `1920x1080`). It is in the desktop's units: on a desktop scaled to 125% a `1920x1080` window covers 2400x1350 pixels. A tiling desktop can choose another size |
| `THAWMERE_VSYNC` | `0\|1` | `1` avoids torn pictures, `0` (the default) allows them where the display system would show them; see Details |
| `THAWMERE_FPS` | `0\|1` | `1` shows the frames per second in the top left corner of the window, renewed twice a second (default `0`). Screenshots do not include it |

### Video

| Variable | Values | Effect |
|---|---|---|
| `THAWMERE_VI_LOG` | `1` | With `THAWMERE_GX=aurora`: adds one line per call of the console video library with its arguments and answer; the per-frame getters (`VIGetTvFormat`, `VIGetRetraceCount`) and the retrace wait log only their first 16 calls |

### Compressed data and mesh maths

| Variable | Values | Effect |
|---|---|---|
| `THAWMERE_ZLIB` | `native\|digest\|check\|game` | The game's zlib decompression: `native` (the default) runs each stream on the system's zlib-ng, `digest` does the same and reports a digest of the output for comparing runs, `check` lets the game's own zlib run and compares the system's zlib-ng with every call (the report counts mismatches and gives a digest of the game's output, which can cover other calls than a `digest` run's), `game` leaves it to the game; a stream that cannot be bound (table full, stream outside memory) stays with the game's zlib. Any other value is reported and the default used |
| `THAWMERE_MESH` | `0\|1` | The game's matrix products, point transforms and vertex skinning: `1` (the default) runs them natively, `0` leaves them to the game; a call with data outside memory, another number format or overlapping buffers stays with the game's code. Skinning also needs the mesh layout file. Any other value is reported and the default used |

### Audio

| Variable | Values | Effect |
|---|---|---|
| `THAWMERE_MENU` | `0\|1\|start` | With `THAWMERE_GX=aurora`: `1` lets Escape and a gamepad's Guide button pause the game: the last picture stays with the launcher's pages over it, and no game time passes until they are closed. A key, button or stick held at that moment reaches the game after it was let go once. F5 and F8 do nothing while the menu is open. The Guide button is no longer HOME then; bind HOME to another input if you need it on a gamepad. The pages show and change the launcher's settings file; a run started without the launcher does not take its options from that file, so the pages can then show values that are not in force. `start` does the same and also opens the pages at the start: the game boots and runs behind them with picture and sound but without input, until Play closes them; Escape and Guide do not. When only the game's extracted files are missing and `--game` is not given, `start` first shows the pages alone, to import them, and the game that then starts does take its options from the settings file (default `0`; the launcher sets `start`, or `1` from its own window) |
| `THAWMERE_MENU_OPTIONS` | `<name>,...` | Set by the launcher: the variables that come from its settings, which the menu may therefore change |
| `THAWMERE_MENU_REQUEST` | `<file>` | Set by the launcher: where the menu writes that the game is to start again, or a copy of the save to be restored, before it ends the game; without it the menu offers neither |
| `THAWMERE_VOLUME` | `0` to `100` | With `THAWMERE_GX=aurora`: the volume of everything played, the Remote speaker included, in percent of the full level (default `100`). The file of `THAWMERE_AUDIO_SINK_FILE` keeps the full level |
| `THAWMERE_RVLAX_POISON` | `links\|internal\|all` | Fills the library's private words with a marker, to find reads of state it should not need |
| `THAWMERE_RVLAX_DUMP` | `1` | After the native audio library's report, prints the state it keeps on the host side (depop values and each owned voice's processing record), to compare two runs where guest memory cannot show a difference |
| `THAWMERE_AUDIO_SINK_FILE` | `<file>` | Writes the library's output as a 32 kHz 16-bit stereo WAV |
| `THAWMERE_AXPROBE` | `<file>` | Measures the audio voice setters: calls them many times on scratch memory with made-up arguments and writes what changed (and the coefficient helper over all inputs); the replaced setters run natively, so its output is compared with one saved from the game's own setters |

### Controller

| Variable | Values | Effect |
|---|---|---|
| `THAWMERE_PAD` | `<retrace:mask,...>` | Scripted controller for testing, with optional pointer, roll, pitch, stick, extension and gesture items; the controller library is native by default; see Details |
| `THAWMERE_INPUT` | `<file>` | With `THAWMERE_GX=aurora`: the bindings file (default `$XDG_CONFIG_HOME/Thawmere/input.ini`, else `~/.config/Thawmere/input.ini`); set but empty is reported and the default used; see Details |
| `THAWMERE_INPUT_LOG` | `0\|1` | In the window mode, on stderr with the retrace the event arrived at (the game usually gets it in the same one): each press and release of a key (F5, F6, F8, F9, F11 and, with `THAWMERE_MENU=1`, Escape excepted) or mouse button, and the mouse position in the picture (`x/y`, -1 to 1, x to the right, y downwards, or `off` outside it), the last one of a retrace and the one before each press. Gamepad input is not logged |
| `THAWMERE_SPEAKER` | `0\|1` | The Remote speaker's sound in the window mode's live output (default `1`); any other value, the empty one included, is reported and `1` used; see Details |
| `THAWMERE_SPEAKER_GAIN` | `<n>`, 0 to 200 | The Remote speaker's level in percent (default 100); an invalid value, the empty one included, is reported and 100 used |
| `THAWMERE_SPEAKER_MUTE` | `honour\|ignore` | Whether muting the Remote speaker silences it on the host (default `honour`); any other value, the empty one included, is reported and `honour` used; see Details |
| `THAWMERE_WPAD_STAGE1` | `1` | Measuring build of the native controller library; see Details |
| `THAWMERE_WPAD_LOG` | `1` | The first 64 calls of each replaced function, with arguments and result, on stderr, each change of the scripted controller's buttons and of a live controller's buttons (Wii Remote with C and Z, and Classic mask), and the first 64 calls of the observed speaker encoder (PCM address, sample count, output buffer) |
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
| `THAWMERE_GX_BYNAME` | `0\|1` | Replaces the game's graphics functions named in the layout by Aurora's graphics API (`aurora`, on by default; `0` runs the game's own graphics code), or checks that against the game (`shadow`, off by default); see Details |
| `THAWMERE_GX_STORE_ORIGIN` | `1` | In the by-name mode of `THAWMERE_GX=aurora`: counts the graphics pipe stores made from inside a replaced function (a missed replacement); off by default because it costs time on the game's thread. The check mode always counts them |
| `THAWMERE_GX_THREAD` | `on\|off` | With `THAWMERE_GX=aurora`: `on` (the default) decodes the graphics commands on their own thread, `off` decodes them at each present on the game's thread. Thread on takes the decoding off the game's thread but is not repeatable to the pixel, because the game reacts to how far the decoder has got; compare pictures between `off` runs, or between runs with `THAWMERE_GX_TOKEN_WAIT=1`. Without the setting, `THAWMERE_GX_DUMP` and `THAWMERE_GX_DRAWLOG` turn the thread off; with `on`, the dump is dropped and the draw log captures the frame after its retrace. `THAWMERE_GX_BYNAME` works with either. Any other value is reported and the default used |
| `THAWMERE_GX_TOKEN_WAIT` | `0\|1` | Test mode with `THAWMERE_GX=aurora` and the decode thread: `1` makes the game's draw sync token reads wait until the decoder reaches the token, so the game sees the same token as with `THAWMERE_GX_THREAD=off` (in the runs measured, the pictures then matched `off` and each other to the pixel), at the cost of the waits; reads still short of the token after the wait are counted in the report; any other value is reported and ignored |
| `THAWMERE_GX_THREAD_STRESS` | `<n>`, 1 to 4096 | Test mode with `THAWMERE_GX=aurora` and the decode thread, with `THAWMERE_GX_BYNAME=0` (in the by-name mode the setting is reported and ignored): the command bytes go to the decoder in pieces of 1 to `n` bytes; an invalid value is reported and ignored |
| `THAWMERE_MENU_TEST` | `<retrace>:<pictures>` | Test mode with `THAWMERE_MENU=1`: the menu opens at the first present from this retrace on and closes after that many pictures; each is saved like a screenshot, without the menu, as `retrace-<n>-menu-<k>.png`. A malformed value is reported and ignored |
| `THAWMERE_GX_SKIP` | `<first>[-<last>]` | Test mode with `THAWMERE_GX=aurora`: no frame is begun after the presents at these retraces, as when the window cannot be drawn to; the commands of those frames are decoded for their state only. A malformed value is reported and ignored |
| `THAWMERE_GX_OMIT` | `<name,...>` | With `THAWMERE_GX=shadow`: leaves these hooks out (a name that is not a hook is reported); `GXInit` cannot be left out |
| `THAWMERE_GX_DUMP_AT` | `<n>` | With `THAWMERE_GX=shadow`: prints both command streams and the differing compare points from compare point `n` - 3; a value that is not a number is reported and ignored |
| `THAWMERE_GX_DUMP_COUNT` | `<n>`, at most 1000000 | With `THAWMERE_GX=shadow`: number of calls printed after `THAWMERE_GX_DUMP_AT` (default 60); an invalid value is reported and 60 is used, a larger one is reported and 1000000 is used |
| `THAWMERE_GX_BACKEND` | `auto\|vulkan\|null` | Aurora backend (default `auto`); anything else falls back to `auto` |
| `THAWMERE_GX_SHOTS` | `<n,...>` | Saves the frames shown at these retraces as PNG files in `private/shots/` (create the folder first); a file holds the rendered picture at its render size, so with `THAWMERE_RES` other than `auto` it is not stretched to the aspect ratio |
| `THAWMERE_GX_DUMP` | `<n>` | Without the decode thread (see `THAWMERE_GX_THREAD`): writes the graphics command bytes of the frame shown at retrace `n` to `private/shots/` |
| `THAWMERE_GX_DRAWLOG` | `<n>` | Writes one `[drawlog]` line to stderr for every texture copy and draw (render pass, viewport, scissor, blend, update masks, projection type, projected bounds in EFB pixels, the texture coordinate and map of each TEV and indirect stage, and each sampled texture with its address, size, coordinate scale and whether it comes from a copy) of the frame shown at retrace `n` without the decode thread (see `THAWMERE_GX_THREAD`), or of the frame after it with the thread, which is then also saved as a screenshot in `private/shots/`. Pressing F9 in the window captures the frame after the key the same way (F9 is kept for this and never reaches the controller bindings). In the by-name mode each texture copy also gets a `[drawlog] by-name copy` line with its guest destination; with the thread these lines come from the game's thread and interleave with the decoder's, so match the n-th by-name line with copy n. A value that is not a number is reported and ignored |
| `THAWMERE_GX_DRAWLOG_COPY` | `<n>` | With `THAWMERE_GX_DRAWLOG`: the shot of the logged frame shows texture copy `n` of the log, counted from 0, as it is at the end of that frame, instead of the picture. Only RGBA8 colour copies can be shown; for any other copy, with the decode thread on (`THAWMERE_GX_THREAD=on`), for a logged frame at which no `THAWMERE_GX_SHOTS` shot is due, for a number past the frame's last copy, and for a value without `THAWMERE_GX_DRAWLOG`, a line is printed and the shot is the normal picture |
| `THAWMERE_HITCH` | `<ms>` | Writes one `[hitch]` line to stderr for every frame that takes longer than `ms` milliseconds, measured from the end of one present to the end of the next, with the game's retraces signalled since the previous present (a count, not wall time) and the end time in seconds of the monotonic clock (the clock of `perf record -k CLOCK_MONOTONIC`). The frame time is split into the time between presents (the game, less the sleeps and waits that follow), the pacing and audio-queue sleeps, (with the decode thread) its waits at syncs, locked-cache DMA and window events, the decode (with the decode thread: the wait for it at the present) and the rest of the present. Then come the interval's disc reads and bytes, the pipelines Aurora finished building in it and those still queued, and the frame's draws, textures created, texture upload bytes and guest texel bytes hashed (left out, with the frame marked skipped, when no frame could be opened). The run report adds the count and the longest frame. 0 or unset is off; a value that is not a number, or over 60000, is reported and ignored |
| `THAWMERE_ASPECT` | `16:9\|4:3` | The console's aspect setting reported to the game; when it is unset or empty the stored setting (see Details, `SYSCONF`) is used if it holds a valid one, else `16:9`; with `THAWMERE_GX=aurora` the picture keeps this aspect ratio, centred in the window, unless `THAWMERE_PICTURE_WIDTH` narrows it |
| `THAWMERE_SKIP_INTRO` | `0\|1` | `1` leaves out the warnings, the legal notice and the publisher's film at the start, so the title comes after about 11 seconds instead of 52; the film into the title stays. Needs the skip intro list (see "Files the runner reads"); default `0` |
| `THAWMERE_LANGUAGE` | `japanese\|english\|german\|french\|spanish\|italian\|dutch\|simplified-chinese\|traditional-chinese\|korean` | The console's language setting reported to the game; when it is unset or empty the stored setting (see Details, `SYSCONF`) is used if it holds a valid one, else `english`. A game follows it only as far as it has texts for that language; the launcher offers `english`, `french` and `spanish` |
| `THAWMERE_SOUND` | `mono\|stereo\|surround` | The console's sound mode setting reported to the game; when it is unset or empty the stored setting is used if it holds a valid one, else `stereo` |
| `THAWMERE_SCREENSAVER` | `on\|off` | The console's screen saver setting reported to the game; when it is unset or empty the stored setting is used if it holds a valid one, else `off`. It is reported at the end of a run and does not change the picture in the window |
| `THAWMERE_PICTURE_WIDTH` | `640` to `720` | With `THAWMERE_GX=aurora`: how much of the console's 720-sample line the picture fills (default `720`, the whole width of the aspect ratio). A smaller number makes the picture narrower in proportion to its height, in a 16:9 window with bars at the sides; the mouse pointer follows it. A game can draw its 3D scene for a line that is not filled; with that number its shapes have their right proportions |
| `THAWMERE_RES` | `auto`, `native`, `2x` to `8x`, `480p` to `3840p` | Render size with `THAWMERE_GX=aurora` (default `1080p`, whatever the window's size; a larger size such as `1440p` or `2160p` (4K) needs a faster graphics card, and also gives the game's shadows more detail while `THAWMERE_SHADOWS` is `auto`; `auto` renders at the window's size): `native` is the game's own 640x480, `2x` to `8x` are multiples of native (`1x` is native), `480p` to `3840p` are a line count, such as `1080p`; the picture is then scaled to the window |
| `THAWMERE_ANISOTROPY` | `16`, `8` or `4` | With `THAWMERE_GX=aurora`: how sharp slanted surfaces stay where the game asks for its highest texture filtering, in samples (default `16`), and half as many where it asks for the middle level; `4` is what the game asks for |
| `THAWMERE_SCALING` | `smooth\|area` | With `THAWMERE_GX=aurora`: how the picture is scaled to the window: `smooth` (the default) blends the nearest pixels, `area` averages every pixel a window pixel covers, which is cleaner when the render size is larger than the window |
| `THAWMERE_FOV` | `80` to `150` | With `THAWMERE_GX=aurora`: how wide the game's scene camera sees, in percent of the original (default `100`), at every zoom: the width of the view, not its angle. A wide view makes everything in the scene smaller, the phone in the hand and papers to read too; what the game draws over the picture, such as prompts and subtitles, keeps its size. Screenshots show it too. It needs the function name `camera_set_view` in the verified map; without it the view stays as it is and the start says so |
| `THAWMERE_SHADOWS` | `auto`, `512`, `1024`, `2048` or `4096` | With `THAWMERE_GX=aurora`: the side of the shadow map in texels. `auto` (the default) draws it at the scale of the picture: 512 at 480 lines, as on the console, 1152 at 1080p, 2304 at 2160p. A larger map gives shadows sharper edges, a smaller one makes a large render size cheaper; screenshots show it too. `4096` needs about 240 MB of graphics memory more, and with `THAWMERE_MSAA=4x` about 850 MB. The game's other, small shadow pictures keep the scale of the picture |
| `THAWMERE_MSAA` | `off\|4x` | With `THAWMERE_GX=aurora`: `4x` draws the picture with four samples a pixel, which smooths the edges of objects (default `off`). It needs more of the graphics card, so at a large render size the game may no longer keep full speed; screenshots show it too. The game reads depth values back, and with `4x` they differ slightly, so small things it does can differ from `off`, such as where a character looks. The first time it is used, objects or effects can be missing for a moment while the graphics pipelines are built |
| `THAWMERE_ANTIALIASING` | `off\|fxaa` | With `THAWMERE_GX=aurora`: `fxaa` smooths the edges of the finished picture before it is scaled to the window (default `off`). Like the two below it changes the window only, not screenshots |
| `THAWMERE_SHARPENING` | `0` to `100` | With `THAWMERE_GX=aurora`: contrast adaptive sharpening at the window's size, in percent (default `0`, off); it also makes the film grain stronger |
| `THAWMERE_GAMMA` | `50` to `200` | With `THAWMERE_GX=aurora`: a gamma exponent times 100 (default `100`, unchanged): each colour from 0 to 1 is raised to 100 divided by this number, so above 100 dark places become brighter, below 100 darker; black and white stay |
| `THAWMERE_FILM_GRAIN` | `0` to `100` | With `THAWMERE_GX=aurora` in the by-name mode: how much of the game's own film grain is drawn, in percent (default `100`, the original). Screenshots show it too. It needs the function name `film_grain_draw` in the verified map; without it the grain keeps its strength and the start says so |
| `THAWMERE_TEXTURES` | `off\|on` | With `THAWMERE_GX=aurora`: `on` shows the pictures of the texture pack folder in place of the game's own textures (default `off`); see "Texture pack" |
| `THAWMERE_TEXTURE_DUMPS` | `0\|1` | With `THAWMERE_GX=aurora`: `1` writes each texture that stays in use for half a second to `$XDG_DATA_HOME/Thawmere/texture_dumps` (else `~/.local/share/Thawmere/texture_dumps`) as a DDS file with the name its replacement needs, to start a texture pack from (default `0`). They are the original's own pictures: keep them to yourself, and do not put them in this repository |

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
- Unset: in a play session (`THAWMERE_GX=aurora`, no `--limit` or `--retraces`, `THAWMERE_PAD` not set at all)
  `$XDG_DATA_HOME/Thawmere/nand` when `XDG_DATA_HOME` is absolute, else `~/.local/share/Thawmere/nand` (made with mode
  0700 when missing); any other run gets no saves.
- Writes are allowed only inside the game's own folder; the start line says where the folder came from, never its path.

**`SYSCONF`**

- The console settings library is native. It looks for the file `shared2/sys/SYSCONF` under the `THAWMERE_NAND` folder
  once, at start-up, and reads it only: nothing is ever written to it or to any other file.
- Without the file, or when it cannot be read or is not a valid settings file of exactly 16384 bytes, every answer is
  the library's default (English, 16:9, screen saver off, stereo, no display offset) unless a variable below
  chooses it, and the run goes on; the start line and the end report say which case it is, never the folder's path.
- With a valid file the stored language, aspect ratio, screen saver, sound mode, display offset, counter bias and Wii
  Remote settings are answered, each when its value is in the valid range and of the expected type; any other item is
  answered with its default and reported once.
- `THAWMERE_ASPECT`, `THAWMERE_LANGUAGE`, `THAWMERE_SOUND` and `THAWMERE_SCREENSAVER` win over the stored aspect ratio,
  language, sound mode and screen saver, with or without a file; the start line and the end report name the source of
  each of the four.
- Settings the game stores during a run stay in memory for that run only.

**`THAWMERE_PAD`**

- Controller 1 connects when the game registers its controller-1 connect callback as a Wii Remote with a Nunchuk
  attached and, from each listed retrace (decimal, strictly increasing, at most 256 steps), holds the buttons of the
  hexadecimal mask (no `0x`). An invalid script is reported and ignored as a whole: headless no controller connects; in
  the window mode the live devices drive controller 1 as if no script were set.
- Optional items may be mixed in as `<retrace>:<name>=<value>` (at most 256, retraces not decreasing, and a script with items under 8192 characters; numbers are
  decimal, pairs are `x/y`). Each takes effect from its retrace on:

  | Item | Value | Effect |
  |---|---|---|
  | `ptr` | `x/y`, each -2 to 2, or `off` | Pointer on screen at (x, y) (-1..1 spans the picture, x to the right, y downwards), or off |
  | `roll` | radians, -3.14159 to 3.14159 | Roll angle; the resting gravity turns with it |
  | `pitch` | radians, -1.5708 to 1.5708 | Pitch angle, positive with the front end of the Wii Remote raised; the resting gravity turns with it |
  | `stick` | `x/y`, each -1 to 1 | Nunchuk stick (y up) |
  | `lstick`, `rstick` | `x/y`, each -1 to 1 | Classic Controller sticks |
  | `trig` | `l/r`, each 0 to 1 | Classic Controller triggers |
  | `cbtn` | hexadecimal mask up to `ffff` | Classic Controller buttons |
  | `ext` | `none`, `nunchuk` or `classic` | Extension from then on (an attach or detach); before the first, `THAWMERE_WPAD_DEVICE` |
  | `gesture`, `release` | a gesture name (see the bindings file), not `flick` | Presses or releases the gesture's binding; `shove` takes its direction from the script's `stick` |

  For example `4500:c00,4510:0,4600:ptr=0/0,10000:800,10010:0`. A script without items behaves exactly as before.
- With a valid script no live device drives controller 1, and that controller's motor does not reach a gamepad. The end
  report counts the script's samples and those with the pointer on.
- The controller library is native by default: the KPAD entry points the game calls (init, read, connect callback,
  pointer parameters, aiming and revise modes) and the WPAD and Balance Board entry points are all replaced by name with
  native code, and no game code of these libraries runs after start-up.
- The controller lies flat with the pointer off screen; at a connect the pointer is turned on one retrace later and the
  data format of the device is set then. Around a change of the device type the records report an error, up to one
  record after the first read that returns the new type.
- The tuning numbers come from the controller tuning layout at the first init (a fallback is reported, never a value).
- The KPAD, WPAD and Balance Board names must be rows of the private map and the KPAD names rows of the verified map,
  else the run stops with exit 2.
- The report adds per-channel lines (samples queued, reads, records, format records, discarded samples, reads with a
  press, pointer-valid records), the tuning count and any number changed since the init, revise mode values other than
  0 and 1 (treated as 0) with their call counts, pointer requests refused, retried and superseded, and call counts.

**Bindings file (`THAWMERE_INPUT`)**

- Read in the window mode only; headless runs never read or write it. When it does not exist it is written there first,
  with every default as a comment. The runner never rewrites an existing file; the menu's Controls page changes single
  lines of it, and the running game then reads it again. The path used is printed to stderr at each reading.
- An invalid line is reported once with its line number and ignored as a whole: what it would have set keeps the value
  an earlier valid line of the same section gave it, or stays at its default when there is none. The game always starts.
  This holds for every setting, binding, `[gestures]` and `[active]` line; one bad or empty input makes a whole binding
  line invalid. A line of 512 characters or more is invalid, and so is a binding line that would give the profile more
  than 96 bindings. Numbers are decimal. A key name SDL does not know is accepted without a report and never acts; one
  longer than 31 characters makes the line invalid. Of several valid lines for the same thing the last counts. A refused
  section header is reported once and the lines under it are ignored.
- In the written file a line that starts with `#` and no blank is a default. To change one, remove its `#` and the `#` of
  the section header above it, then restart. A section header alone changes nothing.
- Sections: `[profile <name>]` (up to 8), `[gestures]` and `[active]`; `#` starts a comment. A section for an existing
  profile name changes that profile.
- Profile settings: `device` (`keyboard` or `gamepad`), `channel` (1-4), `gamepad` (1-4: the gamepad slot),
  `extension` (`none`, `nunchuk` or `classic`; default `nunchuk`), `pointer` (`mouse`, `rstick`, `lstick` or `none`;
  default `mouse` for a keyboard profile and a Classic Controller gamepad profile, `rstick` for any other gamepad
  profile), `filter` (`console`, the console's smoothing, or `direct`), `pointer_speed` (picture widths per second at
  full deflection, 0.05 to 10, default 1), `roll_max` (the largest roll angle in degrees on either side of level, a
  decimal number from 1 to 180, fractions allowed, default 90; it bounds the pitch too, which never passes 90),
  `roll_hold` (`on` or `off`, default `on`: whether the roll and pitch angles stay where they were left), `rumble`
  (`on` or `off`, gamepad profiles only, default `on`).
- Roll: `roll.left` and `roll.right` turn the roll angle and stop at the profile's `roll_max` on either side. With
  `roll_hold = on` the angle stays where it is after the release, and a stick bound to `roll` turns it too: not at all
  up to a deflection of 0.15, then faster the further the stick is pushed, at full deflection as fast as a held key.
  With `roll_hold = off` the angle returns to 0 on release, and a stick sets the angle itself, `roll_max` times its
  deflection (full deflection the maximum, half deflection half of it).
- Pitch: `pitch.up` raises the front end of the Wii Remote, `pitch.down` lowers it, and a stick axis bound to `pitch`
  does both (stick up = front end up). Everything said here about the roll holds for the pitch too, each angle for
  itself; its limit is `roll_max` or 90 degrees, whichever is smaller. When the two axes of one stick turn roll and pitch,
  the smaller deflection counts only from half of the larger one on, so a push that is not quite level turns the roll
  only. With the front end pointing almost straight up or down, the roll hardly changes what the game sees, as with a
  real Wii Remote; it shows again when the pitch comes back. While a push, pull, left or right runs (also from `shove` or
  a flick), the game sees the gravity of a level Wii Remote, because it ignored shoves made at a pitch; both angles stay.
- Mouse tilt: while `tilt` is held, the mouse turns the hand and not the pointer: right and left as `roll.right` and
  `roll.left`, up and down as `pitch.up` and `pitch.down`, 225 degrees for a movement as long as the picture is high.
  The edge of the screen does not stop the movement. The pointer stays where it is, and after the release the system
  cursor is back at the place it had. With `roll_hold = off` the angles wait while `tilt` is held and return after the
  release. While a mouse flick is held too, the movement
  goes to the flick. It works in keyboard and mouse profiles only; a gamepad profile takes the line, but it never acts.
- `roll.center` levels a held roll and pitch: one press brings both angles back to 0; turning one of them meanwhile stops
  the return of that one. With `tilt` held, a mouse movement under 0.01 picture heights does not stop it. It
  works in every profile of the controller, whatever its `roll_hold`; `roll.center = none` removes it.
  `pointer.recenter` changes neither angle. Both are also 0 after the controller disconnected.
- Several profiles on one controller: a stick of a profile with `roll_hold = off` sets the angle while it is
  deflected; otherwise the inputs add up, no faster than one held key. The angle stays when a profile that holds the
  roll took part in the last turn. The largest `roll_max` among the present profiles bounds the angle, so to lower it
  set it in every profile on that controller (the keyboard profile is always present in the window mode). The twist
  gesture is added on top of the angle and is not limited by `roll_max`; the scripted controller's `roll` and
  `pitch` items are not either. A `roll_max` that is not a number from 1 to 180 is an invalid line.
- Gamepad slots: a gamepad takes the lowest free slot when it is added and keeps it until it is removed. After an unplug
  the others do not move up, so `gamepad = 2` means slot 2, not the second gamepad still connected. stderr says which
  slot each gamepad got.
- Bindings: `<target> = <input>, <input>, ...` (up to 8) or `none`; a line replaces the target's bindings.
  Inputs: `key:<SDL scancode name>` (such as `key:Space`, `key:Left Shift`; `key:F5`, `key:F6`, `key:F8`, `key:F9`, `key:F11` and, with `THAWMERE_MENU=1`, `key:Escape` and `pad:guide` have no effect),
  `mouse:left|right|middle|x1|x2`,
  `pad:<button>` (`south`, `east`, `west`, `north`, `back`, `guide`, `start`, `lstick`, `rstick`, `lshoulder`,
  `rshoulder`, `dpup`, `dpdown`, `dpleft`, `dpright`), `pad:left|right` (sticks) and
  `pad:leftx|lefty|rightx|righty|ltrigger|rtrigger` (axes; above half way counts as pressed).
- A `key:` name is a key position, named as on a US keyboard, not what your layout prints on the key. The comma key,
  whose name is the list separator, is written `key:Comma` (on the keypad `key:Keypad Comma`). The backslash key is
  written with a single backslash: `key:\`.
- Targets: Wii Remote `a`, `b`, `one`, `two`, `plus`, `minus`, `home`, `up`, `down`, `left`, `right`; Nunchuk `z`,
  `c`, `stick` (a gamepad stick) and `stick.up|down|left|right`; Classic Controller `classic.a`, `classic.b`,
  `classic.x`, `classic.y`, `classic.l`, `classic.r`, `classic.zl`, `classic.zr`, `classic.plus`, `classic.minus`,
  `classic.home`, `classic.up|down|left|right`, `classic.lstick`, `classic.rstick` (and their `.up|down|left|right`),
  `classic.ltrigger`, `classic.rtrigger`; `gesture.shove|flick|push|pull|left|right|down|repeat|grab|shake|twist`;
  `roll.left`, `roll.right`, `roll` (an axis), `pitch.up`, `pitch.down`, `pitch` (an axis), `roll.center`, `tilt` (held);
  `pointer.recenter`.
- Gesture layer: `layer = <input>` names the layer input (`none` removes it), and `layer.<target> = <input>, ...` binds a
  target that applies only while the layer input is held. The layer input has no function of its own. A button (also a
  trigger or stick click used as one) keeps the meaning it had when it was pressed until it is released: pressed with
  the layer held and having a `layer.` binding it is that target only, else the plain one. A stick or axis follows the
  layer at every moment. An input without a `layer.` binding keeps its function. While the layer is held and the
  pointer stick has a `layer.` binding, the stick pointer keeps its position and recenter does nothing. A Classic
  Controller gamepad profile has no gesture layer.
- Default keyboard and mouse profile (controller 1, Wii Remote with Nunchuk, no gesture layer): mouse = pointer, left
  button or Space = A, right button or Left Shift = B, `1`, `2`, `=` (+), `-` (-), `H` (HOME), arrow keys = D-pad, `Q` =
  Z, `E` = C, `W` `A` `S` `D` = stick; gestures `F` shove, middle button (held) mouse flick, `R` pull, `Z` left, `X`
  right, `V` down, `G` repeat, `T` grab, `C` Nunchuk shake, `Tab` twist (`gesture.push` has no input: shove without the
  stick is a push); `[` and `]` roll, the backslash key levels roll and pitch, Left Ctrl (held) turns the hand with the
  mouse (`tilt`); Backspace recenters a stick pointer. `pitch.up` and `pitch.down` have no input. A bindings file that
  gives Left Ctrl another function gets both; `tilt = none` removes the tilt.
- Default gamepad profile (controller 1, Wii Remote with Nunchuk; buttons named by position, south is the lower face
  button). The right shoulder is the gesture layer:

  | Gamepad input | Alone | With the right shoulder held |
  |---|---|---|
  | left stick | Nunchuk stick | the same |
  | right stick | pointer | x axis: roll (twist), y axis: pitch (up = front end raised); the pointer holds |
  | right stick click | recenter the pointer | twist |
  | left stick click | Nunchuk shake (held) | the same |
  | left trigger | Z | the same |
  | right trigger | B | the same |
  | left shoulder | C | repeated motion (held) |
  | south | A | pull |
  | east | shove | right |
  | west | 1 | left |
  | north | 2 | push |
  | start, back, guide | +, -, HOME | the same |
  | D-pad up | D-pad up | grab |
  | D-pad down | D-pad down | pull-down |
  | D-pad left | D-pad left | level roll and pitch (`roll.center`) |
  | D-pad right | D-pad right | the same |

  Whether a gesture of the layer needs a button held that the layer replaces is not yet known. A bindings file that
  gives the right stick's y axis another function under the layer gets both; `layer.pitch = none` removes the pitch. With
  `layer.roll = none` as well, the right stick moves the pointer under the layer too.
- Classic Controller: a gamepad profile with `extension = classic` maps one to one by position (east = a, south = b,
  north = x, west = y, shoulders = ZL and ZR, triggers = L and R analog with the L and R buttons at full pull, start =
  +, back = -, guide = HOME, D-pad, both sticks; pointer = mouse; rumble drives the Wii Remote's motor). The game has no
  Classic Controller support, so do not expect it to react; loading such a file prints a line saying so. A profile with
  `extension = none` has the Nunchuk layout; its Nunchuk inputs are ignored and counted.
- Active profile per controller: the gamepad profile bound to it while its gamepad is connected, else the keyboard
  profile; `[active]` lines `<channel> = <profile>|default` name it instead (a line naming a profile not bound to that
  channel is invalid). While the named profile's device is absent the default rule applies, with one line on stderr each
  time that begins. A change of the active profile that changes the extension is an attach or detach. Devices of the
  other profiles bound to the controller still drive the Wii Remote's buttons, pointer and gestures; their inputs for an
  extension not presented are ignored and counted in the report. Buttons of all devices combine, the pointer that was taken
  last counts, gestures add. A stick takes the pointer whenever it moves it and with recenter; the mouse takes it from a
  stick only by a net movement of 0.05 picture heights within 0.25 s (none counts while a flick or `tilt`
  is held), so a touch of the mouse, or the mouse leaving the window and coming back, changes nothing.
- Pointer: the game picture's rectangle maps to -1..1 on both axes (x to the right, y downwards; the screen edges the
  game uses are not measured yet); outside it the pointer is off. A stick pointer is off until its stick is first pushed
  past the dead zone or recenter is pressed; it then stays on at its last position until another pointer source takes the
  pointer. It moves at `pointer_speed` and stays inside -1..1.
- The system cursor is hidden while it is over the picture, the mouse is the pointer of a profile whose device is there,
  its controller is connected, not scripted, and the game has its pointer on; otherwise it shows. While `tilt` is held it
  is always hidden.
- Gestures add a made-up waveform to the acceleration (pointing axis, sideways axis, gravity axis; the shake moves the
  Nunchuk alone, on all three): one-shot gestures run once per press, `repeat` and `shake` run while held, `twist` turns
  the roll. Settings in `[gestures]`: `<gesture>.peak` (g, radians for twist), `.samples` (1-400) and `.hz` (0.5-30);
  `shove` and `flick` have none. The defaults of `shake.peak` and `shake.hz` suit the game:
  lower values are a weaker shake, and a higher peak can pass for a push.
- `push`, `pull`, `left` and `right` move the Wii Remote and the Nunchuk together: in the place tested, the game answered
  only when both made the motion (without a Nunchuk the Wii Remote alone moves). `pull` and `left` were answered there.
  `right` (it mirrors `left`), a push to the front and the other gestures are not checked in the game.
- `shove` is the push control: it makes one of these four by the Nunchuk stick when it is pressed. Stick up or near the
  centre (deflection under 0.3) = push, down = pull, left = left, right = right; the larger axis decides. The stick keeps
  working as a stick. The motion has the settings of the gesture it became.
- After one of these motions the game ignores the next for a while, so two of them start at least 70 samples apart (0.7 s
  at the default rate). A press that comes too early is remembered, the latest one only, and starts when the time is up.
- Mouse flick: while `gesture.flick` is held, the mouse pointer stays where it is, and a quick mouse movement (0.08 picture
  heights within 0.25 s) makes the gesture in its direction (up push, down pull, left, right). One sweep gives one
  gesture; the next counts after the mouse has rested for 0.12 s. After the release the pointer goes to the mouse at its
  next movement. It works in keyboard and mouse profiles only; a gamepad profile takes the line, but it never acts.
- A gamepad rumbles while the game runs the motor of its controller and its profile has `rumble = on`; it stops when the
  controller disconnects and at exit. `rumble = off` stops the gamepad's motors only: the game gets the same answers.
- Lines on stderr as things happen, so that they are there after a crash: each gamepad added and removed (slot, instance,
  name, type, or that it is not used); each connect, disconnect and change of profile or device type of a controller
  (retrace, channel, profile or `script` or `none`, device type); the bindings path, or that there is none. With
  `THAWMERE_WPAD_LOG=1` also each change of a live controller's buttons.
- End-of-run line per controller: host samples, samples with the pointer on, gestures fired (with the number of each) and
  inputs ignored.

**Remote speaker**

- The speaker's sound is the PCM the game hands its speaker encoder: each encoder call's PCM is kept by its output
  buffer and queued for the controller when a send of that buffer is accepted. Played only through the window mode's
  live output, never captured (`THAWMERE_AUDIO_SINK_FILE` stays without it).
- Level: the speaker volume the game sets (at most 127) / 127 times `THAWMERE_SPEAKER_GAIN` percent; the default console
  volume gives about 70 %.
- Per controller a 6 kHz queue of at most 200 ms (older samples are dropped); playback starts with 20 ms queued and a
  queue that runs dry waits for that again.
- While the game has a controller's speaker muted, what it sends is not queued. Muting, turning the speaker off and a
  disconnect empty the queue.
- `THAWMERE_SPEAKER_MUTE=ignore` plays what is sent while muted as well, and muting keeps the queue; off and a
  disconnect still empty it. It is there to compare the two by ear; the game gets the same answers either way.
- Report lines: whether mute is honoured, encoder calls seen (and how many without samples), sends paired and unpaired,
  and per controller samples queued, played, dropped (queue full), discarded (mute, off, disconnect), muted and
  underruns. Behind the muted count: how many of those samples are not zero and their largest absolute value (of
  32768); zeros mean the game muted an idle speaker.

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

- With `THAWMERE_GX=aurora` on unless it is `0`; with `THAWMERE_GX=shadow` off unless it is `1`. Any other value is
  reported and the mode's default used; without `THAWMERE_GX=aurora` or `shadow`, `1` is reported and ignored.
- With `THAWMERE_GX=aurora`: the functions in the layout's `byname_replace` list are replaced by Aurora's graphics API
  (the game's function does not run; its bytes come from Aurora, in program order with the game's other command
  bytes).
  - Aurora's own graphics set-up runs before the game's.
  - A replaced `GXBegin` is closed after the game's last vertex byte, counted with the vertex size the CP vertex
    registers decoded from the bytes sent to Aurora give (Aurora's API size is kept as a cross-check count).
  - A replaced `GXCopyTex` gives Aurora a destination of the size the copy writes (the copy source, halved with the box
    filter), not the declared destination size.
  - A replaced `GXGetProjectionv` answers from Aurora's projection.
  - With the decode thread, the commands go to the decoder at the same points as without by-name, except while a
    replaced `GXBegin` is still receiving vertex bytes: a hand-over then waits for the draw to close, a wait covers only
    the commands already handed over, and a draw sync token is held until the next hand-over; each is counted.
  - A texture loaded by a replaced function is hashed once per frame and, when `GXInvalidateTexAll` can be observed
    (otherwise a warning is printed), again after each of its calls, so one the game rewrites in place is uploaded
    again.
  - The layout's `dirty_state` word and `dirty_vat` byte are watched where the game's code would send the dirty state,
    and the report counts each time one is found set.
  - A colour-index texture loaded by a replaced function gets the TLUT register of the palette last loaded under its
    palette name. The game's `GXLoadTlut` still runs; when it returns, the register value is read from the palette
    object at the layout's optional `tlutobj_register` offset and kept until the next `GXInit`. Without the key (one
    line on stderr) or without a palette of that name, Aurora's own register is sent and the load is counted.
  - `GXInit` is hooked in every graphics mode: its hook starts Aurora's state, and the by-name mode refuses to start
    without it.
  - It also replaces the graphics synchronisation and FIFO functions (FIFO set-up, save and status, break point, draw
    sync, draw done, abort) with native ones that treat every command as consumed once Aurora has it (with the decode
    thread, draw done and the break point first wait for the decoder, draw sync sends its token into the command
    stream and draw sync token reads return the token the decoder has reached), registers none of the headless
    stand-ins for them, and sends the write-gather pipe's bytes only to Aurora (no FIFO registers, no copy in memory);
    it refuses to start when the layout lacks the six FIFO object keys, when `GXBegin` or `GXCallDisplayList` ends up
    not replaced, or when one of these functions cannot be hooked.
- With `THAWMERE_GX=shadow`: the by-name check, which compares that command stream with the game's at draws and
  display-list calls, each texture copy field by field (source, destination, format, size, clear; display copies are
  counted), each replaced `GXBegin`'s vertex byte count with the game's, sorts the game's CP vertex descriptor and
  attribute-format writes, before and after a call's first draw, by where their pipe store was made (inside or outside
  the graphics library, or in a display list), and counts pipe stores made from inside replaced functions (both
  by-name modes count these; this count and the sort use the program counter the module sets before each load and
  store). The bytes the game's `GXSetDrawSync` and `GXAbortFrame` write stay out of the compared stream, as the by-name
  mode never sends them. The size registers of texture coordinates no active stage samples with are
  listed as "unused coordinate" and do not count as a difference.
- `byname_replace` is a comma-separated list of plain function names; an entry with a `:` is an error.
- A malformed `byname_replace`, `tlutobj_register`, `dirty_state` or `dirty_vat` key, a FIFO object key set that is
  incomplete or puts a word outside `fifo_object_size`, or a render mode key set that is incomplete or misaligned, in
  the layout stops `THAWMERE_GX=shadow` from starting, and `THAWMERE_GX=aurora` in the by-name mode, which also
  refuses a `byname_replace` naming `GXBegin` without `dirty_state`.

**Video**

- With `THAWMERE_GX=aurora` (with or without `THAWMERE_GX_BYNAME`) the console's video library is native: every one of
  its functions the game calls is replaced by name, and the runner stops, with one line per reason on stderr, when one
  cannot be: a name missing from the symbol map, missing from the verified map at the same address or already handled,
  the layout without its three render mode keys, `OSSleepThread`, `OSWakeupThread` or `__OSUnmaskInterrupts` missing
  (or the last already handled), or no guest memory for the wait queue. The headless, shadow and
  by-name-check runs keep the game's own video code and its retrace tick.
- The tick is NTSC, 60000/1001 Hz, whatever the TV format. It starts when the game first calls the video
  initialisation, and the native library then lets the OS deliver the video interrupt.
- The render mode's frame buffer size reaches Aurora's window when the game configures it. Every other video setting
  (pan, frame buffer, black, gamma, the display offset of the settings file, the screen saver setting) is kept and
  reported but does not change the picture; the encoder setters do nothing.
- The report lists the calls per function, the current settings and the retrace state; an internal function of the
  replaced library being entered, a retrace wait without its guard, or a wait before the first video initialisation is
  reported as it happens and counted.

**`THAWMERE_VSYNC`**

- The game keeps its own time (see `THAWMERE_PACE`), so `1` does not make it smoother or faster; it only prevents torn
  pictures where the display system would show them.
- Where the display system can replace a waiting frame by a newer one (mailbox), `1` and `0` both do that: no torn
  pictures, no waiting for the refresh, and the game goes on while its window is hidden (measured on a wlroots
  desktop). The start line `gx: window` names the way in use.
- Elsewhere `1` waits for the refresh of the display, and a frame that comes too late may be shown at once and tear;
  `0` shows frames at once (they may tear) where that is possible, else waits for the refresh too.
- While it waits for the refresh, the display must refresh at least 59.94 times a second (a normal 60 Hz display is
  enough), else the game slows down to it and the sound breaks up; and the game can stand still, Ctrl-C included,
  while its window is hidden, until the window is shown again.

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
