# Thawmere

**Thawmere runs *Silent Hill: Shattered Memories* (Wii) as a native Linux program.** It is a static recompilation: the
game's PowerPC code is translated to C ahead of time, compiled for your processor, and linked with native replacements
for the console's system libraries. You build it on your own computer from your own disc.

> [!IMPORTANT]
> **This repository contains no game files.** There is no game code, no recompiled output, no artwork, no sound and no
> encryption key in it. You need a copy of the game that you dumped from a disc you own.

> [!NOTE]
> **Status: playable, in development.** The game starts, saves, loads and plays with mouse and keyboard or a gamepad. It
> has not been played from beginning to end yet. A disc image alone is not enough to build it today: see
> [What you need](#what-you-need).

## Contents

- [Features](#features)
- [How it works](#how-it-works)
- [What you need](#what-you-need)
- [Quick start](#quick-start)
- [Controls](#controls)
- [Known limits](#known-limits)
- [Documentation](#documentation)
- [Repository layout](#repository-layout)
- [Legal](#legal)
- [Credits](#credits)
- [License](#license)

## Features

**Picture**

- Render sizes from the console's 480 lines up to 4K (1080p by default), independent of the window size
- 16:9 and 4:3, windowed or fullscreen, optional VSync and FPS counter
- 4x multisampling, edge smoothing, sharpening, gamma and texture filtering up to 16x
- Adjustable field of view, shadow resolution and film grain
- Texture packs in PNG or DDS

**Controls**

- Pointer, gestures and tilt of the Wii Remote and Nunchuk on mouse and keyboard, or on a gamepad alone
- Every game control can be changed while the game runs
- Rumble, and the sound of the Wii Remote's speaker through your own speakers

**Comfort**

- One window: the game runs behind its menu until you choose Play, and the same menu opens while you play
- Import of the disc image inside that window
- Nine save state slots, each keeping the state it held before
- Automatic copies of your save before and after each session
- Optional shortcut past the opening notices

By default the picture is sharper than the console's (1080p and 16x texture filtering) and otherwise follows the
original. The Original preset goes back to 480 lines and the game's own filtering. Every option is separate.

## How it works

1. **Translate.** DolRecomp reads the game's executable and writes C code that does the same work, function by function.
2. **Compile.** That code becomes a native library on your computer, optimised for your processor and, if you wish, with
   a profile of your own play.
3. **Replace.** The runner loads the library and answers the game's calls to the console's system libraries with native
   code.
4. **Present.** Graphics go to Vulkan through Aurora; sound, input and the window go through SDL.

What characterises this approach:

- **Libraries are replaced, not chips.** Audio mixing, controllers, video, saves, console settings and disc reads are
  native code called in place of the originals. There is no emulated sound processor and no emulated Bluetooth. The
  console's operating system library mostly stays the game's own code, recompiled with the rest, and hardware behaviour
  is modelled only where the game's code touches the hardware directly.
- **Heavy work runs natively.** Decompression, matrix products and vertex skinning have native versions, and graphics
  commands are decoded on a thread of their own.
- **The game can be checked against itself.** A headless mode compares the graphics registers written by the game's own code
  with those written by the replacements, which shows differences that the eye would miss.
- **No game addresses or data layouts are in the source.** They are read at run time from files that stay on your
  computer. A guard runs on every commit and refuses game data.

## What you need

| | |
|---|---|
| Game | Your own dump of the USA release (`.rvz`, `.wia`, `.iso`, `.wbfs`, `.ciso`, `.gcz` or `.nfs`) |
| System | Linux on x86-64 |
| Graphics | A card and driver with Vulkan |
| Free space | 4.8 GB for the extracted game, and room for the build |
| Tools | CMake 3.25 or newer, Ninja, clang, lld, pkg-config, curl, Git and Python 3 |
| Libraries | SDL3, zlib-ng and others: see [Building](docs/building.md#dependencies) |
| Map files | Function names and data layouts of your copy of the game, in `private/maps/` |

> [!WARNING]
> **The map files are not included**, because they are derived from the game. `tools/sdk_symbols` produces a first symbol
> map from your copy. The verified map and the layout files have to be made by hand.
> [Running the game directly](docs/running.md#files-the-runner-reads) lists them and says where each format is described.

## Quick start

```sh
git clone --recursive <repository> thawmere
cd thawmere
mkdir -p private/maps                   # put your disc image in private/
scripts/extract-disc.sh                 # extracts the disc image
scripts/build-linux.sh                  # translates and compiles the game, then builds the runner and the launcher
                                        # before the first start: put the map files in private/maps/
build/linux-x86_64/launcher/thawmere-launcher
```

`private/` and `build/` are ignored by Git, so Git leaves the files of the game out of commits.

## Controls

| Action | Keyboard and mouse | Gamepad |
|---|---|---|
| Move | `W` `A` `S` `D` | Left stick |
| Point | Mouse | Right stick |
| A, B | Left button, right button | South button, right trigger |
| Z, C | `Q`, `E` | Left trigger, left shoulder |
| 1, 2 | `1`, `2` | West button, north button |
| Shove | `F` | East button |
| Shake the Nunchuk | `C` | Left stick click |
| Tilt the hand | Hold Left Ctrl and move the mouse | Hold the right shoulder and move the right stick |
| Level the hand | Backslash | Right shoulder with D-pad left |
| Menu | `Esc` | Guide |
| Save state, load state, next slot | `F5`, `F8`, `F6` | Saves page of the menu |
| Fullscreen | `F11` | Display page of the menu |

Gamepad buttons are named by position; the south button is the lowest one. The complete list, with the other gestures
and the format of the bindings file, is in [Controls](docs/controls.md).

## Known limits

- Only the USA release is supported, and only Linux on x86-64.
- Real Wii Remotes cannot be used yet, and the motion sensors of a gamepad are not read.
- Moving into another area can cause a short hitch.
- With VSync on, some graphics drivers stop the game while its window is hidden.
- With multisampling on, small details, such as where a character looks, can differ from the original.

## Documentation

| Page | Contents |
|---|---|
| [Building](docs/building.md) | Dependencies, build options, profile-guided optimisation, tests |
| [Launcher](docs/launcher.md) | The menu, disc import, save states, backups, texture packs |
| [Controls](docs/controls.md) | Default layouts and the bindings file |
| [Settings](docs/settings.md) | Every environment variable |
| [Running the game directly](docs/running.md) | Command line, files the runner reads and their formats |
| [Reuse and provenance](REUSE.md) | Origin and licence of the code |

## Repository layout

| Path | Purpose |
|---|---|
| `native/` | The runner: memory, threads, timing and the native system libraries |
| `launcher/` | The menu, the settings and the disc import |
| `lib/ModernGekko` | Submodule with the recompiler and the runtime |
| `patches/` | Changes to third-party code, applied when building |
| `tools/` | Disc and executable readers, symbol map builder, analysis scripts |
| `scripts/` | Build, tests, disc extraction and the commit guard |
| `tests/` | Unit tests on synthetic data |
| `docs/` | Documentation |

## Legal

Thawmere is **not affiliated with or endorsed by Konami, Climax Studios or Nintendo**. All trademarks belong to their
owners.

- Use only a copy of the game that you own. This project does not provide game files, keys or links to them.
- **Do not share builds.** The compiled game module is derived from the game's code, and save states contain the game's
  memory.
- `scripts/legal-check.sh` refuses commits that contain game data. It is a safety net with limits, not a guarantee.

## Credits

Thawmere builds on ModernGekko and DolRecomp, which translate the game and provide the runtime, and on Aurora for
graphics. It uses SDL, Dawn, RmlUi, zlib-ng and the Noto Sans fonts. [REUSE.md](REUSE.md) lists the origin and licence
of each part.

## License

GPL-3.0-or-later; see [LICENSE](LICENSE). Third-party parts keep their own licences.
