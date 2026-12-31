<div align="center">

<h1><img src="docs/images/banner.svg" alt="Alchemilla" width="720"></h1>

An unofficial SHSM (Wii) recompilation for Linux. Requires your own copy of the game.

![Licence: GPL-3.0-or-later](https://img.shields.io/badge/licence-GPL--3.0--or--later-4c6a92?style=flat-square)
![Platform: Linux x86-64](https://img.shields.io/badge/platform-Linux%20x86--64-4c6a92?style=flat-square)
![Graphics: Vulkan and OpenGL](https://img.shields.io/badge/graphics-Vulkan%20%7C%20OpenGL-4c6a92?style=flat-square)
![Language: C and C++](https://img.shields.io/badge/language-C%20%7C%20C%2B%2B-4c6a92?style=flat-square)
![Status: playable](https://img.shields.io/badge/status-playable-5f8a6b?style=flat-square)

[Quick start](#quick-start) · [Status](#status) · [Controls](#controls) · [FAQ](#faq) ·
[Troubleshooting](docs/troubleshooting.md) · [Documentation](#documentation)

</div>

---

**Alchemilla runs *Silent Hill: Shattered Memories* (Wii) as a native Linux program.** It is a static recompilation: the
game's PowerPC code is translated to C ahead of time, compiled for your processor, and linked with native replacements
for the console's system libraries. You download one file, select the image of your own disc, and the launcher makes the
game from it on your computer.

Alchemilla is a **Linux-first project**: it is developed and tested on Linux, and Linux is the only system it supports
today.

> [!IMPORTANT]
> **This repository contains no game files.** It has none of the game's code, recompiled output, artwork or sound, and
> no encryption key. You need a copy of the game that you dumped from a disc you own.

## Contents

- [Status](#status)
- [What makes it different](#what-makes-it-different)
- [Features](#features)
- [How it works](#how-it-works)
- [What you need](#what-you-need)
- [Dependencies](#dependencies)
- [Quick start](#quick-start)
- [Building from source](#building-from-source)
- [Controls](#controls)
- [Known limits](#known-limits)
- [FAQ](#faq)
- [Documentation](#documentation)
- [Repository layout](#repository-layout)
- [Contributing](#contributing)
- [Use of AI tools](#use-of-ai-tools)
- [Legal](#legal)
- [Credits](#credits)
- [License](#license)

## Status

Playable, in development.

| | |
|---|---|
| ✅ Start and play | The game starts and can be played in 3D from its menu on |
| ✅ Picture | Up to 4K, with the options under [Features](#features) |
| ✅ Sound | Music, voices, effects and the Wii Remote's speaker |
| ✅ Controls | Mouse and keyboard, or a gamepad |
| ✅ Saves | The game's own saves, save states and automatic copies |
| ❌ Real Wii Remotes, motion sensors of a gamepad | Not supported |
| ❌ Other releases of the game, other systems | Not supported |

The computer it is developed and tested on is listed here. These are not minimum requirements; other hardware has not
been tried.

| | |
|---|---|
| Processor | AMD Ryzen 7 7800X3D |
| Memory | 32 GB |
| Graphics | AMD Radeon RX 580 with 8 GB of memory, Mesa's Vulkan driver |
| System | Arch Linux, Wayland (Hyprland) |
| Controls | Mouse and keyboard, 8BitDo gamepad |

## What makes it different

Recompiling a game replaces the console's processor. The rest of the console still has to come from somewhere, and a
common answer is to put an emulator's hardware layer underneath: the game's code is native, but it still talks to
emulated chips. Alchemilla replaces the console's system libraries instead, so the game's calls are answered by ordinary
native code.

| When the game... | Typically, with emulated hardware | In Alchemilla |
|---|---|---|
| plays a sound | An emulated sound processor, or a stand-in for its program, mixes the voices | A native mixer produces the sound |
| reads the controller | An emulated Bluetooth adapter talks to an emulated Wii Remote | Native code turns your mouse, keys or gamepad into the controller's state |
| draws a frame | An emulated graphics chip reads the commands from the console's memory | Its graphics calls go to a native library, which turns them into Vulkan or OpenGL commands; commands the game writes itself are decoded the same way |
| saves | The console's storage system is emulated | A native library writes files to a folder |
| unpacks data or moves a character's mesh | The game's code does it, translated | Native versions of the same routines can do it |

Other highlights:

- **One window.** Disc import, settings, controls and save states are in a menu that also opens over the
  running game. No separate emulator has to be installed or configured.
- **Checked against the original.** A headless mode runs the game's own graphics code beside the replacement and
  compares the graphics registers both produce, which shows differences that the eye would miss.
- **Tuned to your computer.** The game is compiled for your processor and can be optimised with a profile of your own
  play. Graphics commands are decoded on a thread of their own.
- **No game data in the source.** The lists in `maps/` say where things are in the game; its code, pictures, sound and
  text are not in this repository, and a guard checks every commit for them.

Some of the console remains: most of its operating system library is the game's own code, recompiled with the rest, and
hardware behaviour is modelled where the game's code touches the hardware directly.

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
4. **Present.** Graphics go to Vulkan or OpenGL through Aurora; sound, input and the window go through SDL.

[Architecture](docs/architecture.md) describes the parts in more detail.

## What you need

| | |
|---|---|
| Game | Your own dump of the USA release (`.rvz`, `.wia`, `.iso`, `.wbfs`, `.ciso`, `.gcz` or `.nfs`) |
| System | Linux on x86-64 with glibc 2.38 or newer: Ubuntu 24.04, Debian 13, Fedora 39, Linux Mint 22, or newer, or a current Arch Linux or openSUSE Tumbleweed |
| Processor | One with SSE4.2 (x86-64-v2), which nearly every one since 2009 has |
| Graphics | A graphics card with a Vulkan driver (preferred), or with OpenGL ES 3.1 and X11 or Xwayland |
| For the first import | An internet connection, and `curl` or `wget`, which most systems have: the launcher downloads `nodtool`, which reads disc images |
| Free space | 4.8 GB to import the disc image (the extracted game takes 3.7 GB) and 1 GB to prepare it |

To build from source you also need the [dependencies](#dependencies) and about 2 GB more, 3 GB after the game module is
rebuilt.

## Dependencies

Only for [building from source](#building-from-source); the download brings its compiler and libraries with it. Install what the build
needs with the command for your distribution:

**Arch Linux, Manjaro, EndeavourOS**

```sh
sudo pacman -S --needed cmake ninja clang compiler-rt lld llvm pkgconf curl git python \
  sdl3 fmt xxhash gtest abseil-cpp zlib zlib-ng libpng freetype2 sqlite zstd
```

**Fedora**

```sh
sudo dnf install cmake ninja-build clang compiler-rt lld llvm pkgconf-pkg-config curl git python3 diffutils \
  SDL3-devel fmt-devel xxhash-devel gtest-devel abseil-cpp-devel zlib-devel zlib-ng-devel libpng-devel \
  freetype-devel sqlite-devel libzstd-devel
```

**openSUSE Tumbleweed**

```sh
sudo zypper install cmake ninja clang lld llvm pkgconf curl git python3 diffutils \
  SDL3-devel fmt-devel xxhash-devel gtest gmock abseil-cpp-devel zlib-devel zlib-ng-devel libpng16-devel \
  freetype2-devel sqlite3-devel libzstd-devel
```

**Ubuntu 26.04**

```sh
sudo apt install cmake ninja-build clang libclang-rt-dev lld llvm pkg-config curl git python3 \
  libsdl3-dev libxxhash-dev libgtest-dev libabsl-dev zlib1g-dev libpng-dev libfreetype-dev libsqlite3-dev libzstd-dev
```

**Debian 13, Ubuntu 24.04, Linux Mint 22**

Their SDL3 is missing or too old, so the build makes its own. The second part of the list is what SDL3 needs for that.

```sh
sudo apt install cmake ninja-build clang libclang-rt-dev lld llvm pkg-config curl git python3 \
  libxxhash-dev libgtest-dev libabsl-dev zlib1g-dev libpng-dev libfreetype-dev libsqlite3-dev libzstd-dev \
  libasound2-dev libpulse-dev libpipewire-0.3-dev libx11-dev libxext-dev libxrandr-dev libxcursor-dev \
  libxfixes-dev libxi-dev libxss-dev libxtst-dev libxkbcommon-dev libwayland-dev libdecor-0-dev \
  libegl-dev libgles-dev libdrm-dev libgbm-dev libdbus-1-dev libudev-dev libusb-1.0-0-dev
```

The commands for Arch Linux, Fedora 45, openSUSE Tumbleweed, Ubuntu 26.04 and 24.04 and Debian 13 were each tried on a
clean system with a build and all tests, before the last updates of Aurora. The others in the headings use the packages
of Arch Linux or Ubuntu and were not tried. The checks on GitHub build the programs and run the tests on Ubuntu 26.04
for every push to `main` and every pull request. On another distribution, install the same things under the names used
there.

### What each one is for

| Needed | For |
|---|---|
| CMake 3.25 or newer, Ninja, pkg-config, Python 3, Git, curl | Building and downloading |
| clang and lld | Compiling the programs and the game |
| libxxhash, GoogleTest, abseil, zlib, libpng, FreeType, SQLite 3, zstd | Libraries that Aurora and the runner use |
| A Vulkan driver, or OpenGL ES 3.1 with X11 or Xwayland | Playing. Most systems have it already |

| Optional | Without it |
|---|---|
| SDL3 3.4 or newer | The build downloads and compiles 3.4.10 |
| zlib-ng 2.1 or newer | The build downloads and compiles 2.3.3 |
| fmt 11 or newer | The build downloads it |
| llvm | No [profile of your own play](docs/building.md#game-modules) |
| The runtime library of clang (`compiler-rt`, `libclang-rt-dev`) | The [tests](docs/building.md#tests) and a profile cannot be built |
| capstone, Pillow and zstandard for Python (`tools/requirements.txt`) | Some analysis scripts in `tools/` do not run |

The Vulkan driver for AMD and Intel cards is `mesa-vulkan-drivers` on Debian, Ubuntu, Mint and Fedora, `vulkan-radeon`
or `vulkan-intel` on Arch Linux, and `libvulkan_radeon` or `libvulkan_intel` on openSUSE. NVIDIA's own driver contains
its Vulkan driver.

The first build also downloads Dawn, Dear ImGui, RmlUi and Tracy into `build/`, all in fixed versions.

## Quick start

1. Download `Alchemilla-x86_64.AppImage` from the
   [releases](https://github.com/paulorivera27/alchemilla-shsm-recomp/releases).
2. Make it executable: in the file's properties, or with `chmod +x Alchemilla-x86_64.AppImage`.
3. Open it and select your disc image. The first time, the launcher downloads `nodtool`, which reads disc images.
4. Wait while the launcher copies the game's files and prepares the game for your computer. This happens once, and
   again after an update that changes how the game is made. It takes about 5 minutes on a fast processor with
   16 threads, and longer on others.
5. Press Play.

The game's files and the prepared game are kept in `~/.local/share/Alchemilla/game`. Your disc image is only read; you
can move it away afterwards.

To remove everything, delete the AppImage and the folders `~/.local/share/Alchemilla`, `~/.config/Alchemilla`,
`~/.local/state/Alchemilla` and `~/.cache/Alchemilla`. Your saves are in `~/.local/share/Alchemilla`, too: delete only
`game` in it to keep them. If you put your disc image in one of these folders, move it out first.

## Building from source

```sh
git clone https://github.com/paulorivera27/alchemilla-shsm-recomp.git alchemilla
cd alchemilla
scripts/get-submodules.sh               # downloads the third-party code
mkdir -p private
cp /path/to/your/image.rvz private/     # your own disc image
scripts/extract-disc.sh                 # extracts the disc image
scripts/build-linux.sh                  # translates and compiles the game, then builds the runner and the launcher
build/linux-x86_64/launcher/alchemilla-launcher
```

[Building](docs/building.md) goes through these steps one by one and lists every parameter of the scripts.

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

- Only the USA release is supported, and only Linux on x86-64. If there is more than one revision of that disc, only one
  has been tried, and the import does not check it.
- Real Wii Remotes cannot be used yet, and the motion sensors of a gamepad are not read.
- Moving into another area can cause a short hitch.
- With VSync on, some graphics drivers stop the game while its window is hidden.
- With multisampling on, small details, such as where a character looks, can differ from the original.

## FAQ

**Is it an emulator?**
No. The game's code is translated and compiled before you play, and most of the console's system libraries are replaced
with native code. Its operating system library is mostly the game's own code, recompiled, and a few parts still follow
the hardware; see [What makes it different](#what-makes-it-different).

**Is it a decompilation?**
No. The game's source code is not reconstructed. The translated code is made for the compiler, not for people to read.

**Where do I get the game?**
From a disc you own. This project does not provide the game or links to it.

**Why does the first start take so long?**
The compiled game contains the game's code, so it cannot be shared. The download contains a compiler, and your computer
makes the game from your disc with it, once.

**Which release of the game works?**
Only the USA release.

**Where are my saves and settings?**
Saves are in `~/.local/share/Alchemilla` and settings in `~/.config/Alchemilla`. A new version leaves both alone.

**Can I use texture packs?**
Yes, PNG and DDS packs with the file names Dolphin uses. [Launcher](docs/launcher.md) says where they go.

**Will it run on Windows, macOS or a handheld?**
Only Linux on x86-64 is supported.

**Does it run without Vulkan?**
It should. Alchemilla looks for Vulkan and OpenGL at each start, takes Vulkan when it reaches your graphics card and
OpenGL otherwise, and the Display page offers what it found. OpenGL is new and has been tried on one AMD card only;
Vulkan is what is played and tested. OpenGL draws through X11, which on Wayland means Xwayland.

**It does not start, or runs slowly. What now?**
[Troubleshooting](docs/troubleshooting.md) lists common problems, where the logs are and what a report needs.

## Documentation

| Page | Contents |
|---|---|
| [Architecture](docs/architecture.md) | How the parts fit together, for people who want to read or change the code |
| [Building](docs/building.md) | Dependencies, building from the command line, every script and its parameters, tests |
| [Updating](docs/updating.md) | Versions of the third-party parts, how to move to newer ones, the checks on GitHub |
| [Launcher](docs/launcher.md) | The menu, disc import, save states, backups, texture packs |
| [Controls](docs/controls.md) | Default layouts and the bindings file |
| [Settings](docs/settings.md) | Every environment variable |
| [Troubleshooting](docs/troubleshooting.md) | Common problems, logs, how to report one |
| [Running the game directly](docs/running.md) | Command line, files the runner reads and their formats |
| [Reuse and provenance](REUSE.md) | Origin and licence of the code |

## Repository layout

| Path | Purpose |
|---|---|
| `native/` | The runner: memory, threads, timing and the native system libraries |
| `launcher/` | The menu, the settings and the disc import |
| `extern/DolRecomp` | Submodule with the recompiler |
| `extern/RecompCore` | Submodule with the processor runtime |
| `extern/aurora` | Submodule with the graphics library |
| `patches/` | Changes to third-party code, applied when building |
| `maps/` | Names, addresses and layouts the runner needs to find its way in the game |
| `cmake/` | Libraries downloaded when the system has none |
| `module/` | C headers for preparing the game without a system compiler |
| `licences/` | Licence texts of downloaded parts that the release contains |
| `tools/` | Disc and executable readers, symbol map builder, analysis scripts; see [the list](tools/README.md) |
| `scripts/` | Build, tests, disc extraction and the commit guard |
| `tests/` | Unit tests on synthetic data |
| `docs/` | Documentation |

## Contributing

Reports and changes are welcome. [Contributing](CONTRIBUTING.md) has the rules; the first one is that no data of the
game may be part of them.

## Use of AI tools

Alchemilla is developed with the help of AI tools. They were used for code, tests, analysis, documentation and the logo.
The author directs the work, tests the game by playing it and decides what goes in. Automated tests, and for some parts
comparisons with the game's own code, are used to check the results. [Reuse and provenance](REUSE.md) says how the
clean-room parts were written.

## Legal

Alchemilla is **not affiliated with or endorsed by Konami, Climax Studios or Nintendo**. All trademarks belong to their
owners.

- Use only a copy of the game that you own. This project does not provide game files, keys or links to them.
- **Do not share the compiled game module, your `build/` folder or save states.** The module, which is in `build/`, is
  made from the game's code, and save states contain the game's memory. The launcher and the runner contain neither.
- `scripts/legal-check.sh` refuses commits that contain game data.

## Credits

Alchemilla builds on [DolRecomp](https://github.com/ExpansionPak/DolRecomp), which translates the game,
[RecompCore](https://github.com/ExpansionPak/RecompCore), which provides the processor runtime, and
[Aurora](https://github.com/encounter/aurora) for graphics. It began on
[ModernGekko](https://github.com/ExpansionPak/ModernGekko) by ExpansionPak, which brought the first two together.
It uses SDL, Dawn, RmlUi, zlib-ng and the Noto Sans fonts.
[REUSE.md](REUSE.md) lists the origin and licence of each part, and
[the exact versions](REUSE.md#versions-of-the-main-parts) of DolRecomp, RecompCore and Aurora.

## License

GPL-3.0-or-later; see [LICENSE](LICENSE). Third-party parts keep their own licences.
