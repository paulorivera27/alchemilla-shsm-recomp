# Architecture

How Alchemilla is put together, for people who want to read or change the code. This page describes the project's own
code. It gives no addresses or data layouts of the game, and changes to it should keep it that way.

## Overview

```mermaid
flowchart TD
    disc["Your disc image"] -->|extract| files["Extracted game files"]
    files -->|DolRecomp: PowerPC to C| c["Generated C code"]
    c -->|clang| module["Game module (.so)"]
    launcher["Launcher"] -->|starts, passes settings| runner["Runner"]
    module -->|loaded at start| runner
    maps["Map files"] --> runner
    files --> runner
    runner --> aurora["Aurora: Vulkan or OpenGL"]
    runner --> sdl["SDL3: window, sound, input"]
```

Three parts work together at run time:

| Part | Source | Role |
|---|---|---|
| Game module | Generated in `build/` from your disc | The game's own code, compiled for your processor |
| Runner | `native/` | Provides the console's memory, time and system libraries, and runs the module |
| Launcher | `launcher/` | Settings, disc import and save states; starts the runner |

The game module is derived from the game. Nothing in `build/` is part of the repository, and the
[download](building.md#the-download) contains no module: its launcher makes one from the player's disc.
`native/app_paths.c` decides whether the programs use a package or the source tree.

## The game module

DolRecomp translates the executable function by function. The generated code works on a `CPUState` structure, which
holds the console's registers, and on a block of memory laid out as the console's. The module provides a dispatch
function: given an address, it runs the code there and returns when it needs the runner.

The build can produce two optimisation levels and can use a profile of your own play; see
[Building](building.md#game-modules).

## The runner

### Start-up

`main` in `native/runner.c` prepares a run in this order:

1. Creates the processor state and memory, and fills the low memory as the console's loader does (`boot`).
2. Loads the map files and the game module.
3. Registers the native libraries, each through its own `*_hooks_init` or similar function.
4. Opens the window and the sound device, or starts one of the headless modes.
5. Enters the run loop at the game's entry point.

When the game files are missing, the window opens first, so that the disc can be imported.

### Run loop

The loop repeats these steps until the game ends, the window closes or a limit is reached:

1. Saves or loads a state, if one was asked for.
2. Raises the timers and retraces that are due.
3. Delivers waiting callbacks to the game.
4. Runs the module from the current address. Code that is not in the module, and the system instructions the module
   leaves out, go to a small interpreter (`interp`).

When the game waits in an idle loop, the runner moves the console's clock to the next event instead of spinning.

### Function replacement

`hooks` holds a table from addresses to native functions. The source refers to a library function only by its name; the
address comes from the map files at run time. When the game calls a replaced function, the native one runs with the same
arguments and returns to the caller. A second, verified map lists the functions found by examining the game, and
several libraries refuse to replace a function that is not on it.

Structure offsets that a replacement needs come from the layout files in the same folder. This keeps addresses and
data layouts out of the source.

### Threads and time

- The game's threads are the console's own: its recompiled operating system library schedules them, and all of them run
  on one host thread, one at a time.
- `timers` keeps the console's clock and the video retraces (60000/1001 per second). `pace` keeps the retraces in step
  with real time in a window; headless runs go as fast as they can.
- Graphics commands are decoded on a second host thread by default. The game's thread waits for it where the game
  expects the graphics processor to have finished, when a picture is shown, and in a few other places where both use the
  same data.

## Native system libraries

| Area | Source | Notes |
|---|---|---|
| Graphics | `gx_hooks`, `gx_aurora`, `gx_sync`, `gx_copies`, `gxfifo` | Calls go to Aurora's graphics API; commands the game writes itself are passed on in order |
| Video | `vi` | Retrace callbacks and display settings |
| Audio | `rvlax*`, `ai`, `audio`, `audio_sink` | Mixes the game's voices in native code; no sound processor is emulated |
| Controllers | `wpad`, `kpad*`, `host_input`, `speaker` | Turns mouse, keyboard and gamepad into the state of a Wii Remote and Nunchuk |
| Saves | `nand` | Keeps the console's storage in an ordinary folder |
| Console settings | `sc` | Language, aspect ratio, sound mode |
| Disc | `dvd` | Reads the extracted files |
| Power and reset | `stm` | Ends the run when the game asks for it |
| Decompression | `inflate_hooks` | zlib-ng in place of the game's zlib |
| Mesh arithmetic | `mesh*` | Matrix products and vertex skinning |

[Reuse and provenance](../REUSE.md) records how each of these was written and which ones were clean-room work.

### Graphics modes

| Mode | Purpose |
|---|---|
| Window (`ALCHEMILLA_GX=aurora`) | Normal play |
| Headless (no value) | Fast runs without a picture, for tests |
| Shadow (`ALCHEMILLA_GX=shadow`) | Runs the game's graphics code and Aurora's side by side and compares the registers both produce |

### Save states

A state holds the console's memory and what the native libraries need to go on from there. Console settings changed
during a run are not included. Each library that takes part describes its state once, in one
function used for both saving and loading (`state_io`), so the two cannot drift apart. States are separate from the
game's own saves. They contain the game's memory and must not be shared.

## The launcher

- The launcher passes the game's options to the runner as environment variables, so the runner can also be started with
  the same options from the command line. [Settings](settings.md) lists the variables.
- The launcher starts the runner as a separate process. The menu pages are a library of their own (`alchemilla-pages`),
  which the runner also uses to show the same menu over the running game.
- The logic (settings, controls, backups, save states, disc import) is kept apart from the pages, so that it can be
  tested without a window.

## Third-party code

Three submodules in `extern/`, each pinned to one commit, bring the third-party code: DolRecomp translates the game,
RecompCore has the processor runtime and the template the game module is built with, and Aurora draws. Of RecompCore
only `GXRuntime/`, `module-template/` and the headers of `StaticRecomp/` are used; its own submodules are not needed.
DolRecomp brings one small submodule, tomlc17, which `scripts/get-submodules.sh` also downloads.
Changes to the three are kept as patch files in `patches/` and applied by the build, so that the difference from the
original stays visible. [patches/README.md](../patches/README.md) describes them.

## Checks

- **Unit tests** cover the native libraries and the launcher's logic with synthetic data. They need no game files.
- **Shadow runs** compare the graphics replacements with the game's own code. They need your copy of the game.
- **The commit guard** (`scripts/legal-check.sh`) checks every commit for game data, builds and restricted names.

## Rules for changes

- No game data or disassembly in the source, the documentation or the commit messages. They belong in `private/`, which
  Git ignores. Refer to a function by a descriptive name; addresses and layouts stay in the files in `maps/`.
- Replace a library function only after checking what the function is.
- A clean-room library is changed only by someone who has not read the disassembly of the original.
- Record the origin and licence of any code from elsewhere in [REUSE.md](../REUSE.md).
