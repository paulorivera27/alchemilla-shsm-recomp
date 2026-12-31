# Troubleshooting

## Where to look first

| File | Contents |
|---|---|
| `~/.local/state/Alchemilla/game.log` | Output of the last game started from the launcher; `game.log.previous` is the one before |
| `~/.local/state/Alchemilla/disc.log` | Output of the last disc import or preparation of the game |
| `~/.config/Alchemilla/settings.ini` | The settings of the menu |
| `~/.config/Alchemilla/input.ini` | The controls |
| `~/.local/share/Alchemilla/` | Save storage (`nand`), save states (`states`), copies of the save (`backups`) and texture packs (`textures`) |

With `XDG_STATE_HOME`, `XDG_CONFIG_HOME` or `XDG_DATA_HOME` set, the files are in the folder `Alchemilla` there.

## The download

| Problem | What to do |
|---|---|
| The file does not open, or a message names FUSE | Start it with `./Alchemilla-x86_64.AppImage --appimage-extract-and-run` |
| "version `GLIBC_2.38' not found" | The system is too old for the download; see [What you need](../README.md#what-you-need) |
| "The tool that reads disc images is not available" | Connect to the internet for the first import; `curl` or `wget` must be installed |
| "The game could not be prepared for this computer" | The Play page and `disc.log` show the reason. Close other programs when memory ran out, then choose "Prepare the game" |
| "The game has not been prepared for this computer yet", although it was | The processor or the version changed; choose "Prepare the game" |
| "its drive does not allow programs" | The drive is mounted with `noexec`. Start the file with `XDG_DATA_HOME=/folder/on/another/drive ./Alchemilla-x86_64.AppImage`, every time; the saves are then there, too |
| "is in the folder of the extracted games" | Move the disc image out of `~/.local/share/Alchemilla/game/extracted` |

## The build

| Problem | What to do |
|---|---|
| "no disc image in private/" | Put your dump in `private/`, or pass its path to `scripts/extract-disc.sh` |
| "is not a readable disc image" | The file is damaged or not one of the kinds listed in [Building](building.md#other-scripts) |
| `nodtool` cannot be downloaded | Install it yourself and name it in `NODTOOL` |
| CMake does not find a library | Install the packages under [Dependencies](../README.md#dependencies) |
| "is not downloaded yet", a folder in `extern/` is empty, or "tomlc17 submodule is missing" | `scripts/get-submodules.sh` |
| The first build takes too long | `MODULES=0 scripts/build-linux.sh` makes a slower game module in less time |

## The game does not start

The launcher lists what is missing instead of the Play button.

| Message | What to do |
|---|---|
| "Alchemilla is not completely set up" | Download the file again; in a source tree, run `scripts/build-linux.sh` |
| "The game has not been prepared for this computer yet" | Choose "Prepare the game"; in a source tree, run `scripts/build-linux.sh` |
| "Some setup files are missing" | Download the file again; in a source tree, get the named files back with `git checkout -- maps`. For another release of the game there are none |
| "The game's files are missing" or "incomplete" | Select your disc image on the Play page, or remove the folder the message names |
| "There is more than one game" | Keep one of the folders it names |
| "The game is already running" | Close the other game, or the program that has the save folder open |

"No working graphics driver was found" means that neither Vulkan nor OpenGL works. Install the Vulkan driver of your
graphics card; `vulkaninfo --summary` (package `vulkan-tools` on Arch Linux) must then list the card. For OpenGL, X11 or
Xwayland has to be running.

If the window stays blank or the picture is wrong, choose the other entry of Graphics system on the Display page, or start
with `ALCHEMILLA_GX_BACKEND=opengl` or `ALCHEMILLA_GX_BACKEND=vulkan`.

## The game runs badly

- **Low frame rate:** on the Graphics page, first switch Multisampling off, then lower Render resolution and set Shadow
  resolution to Automatic or 512. The FPS counter is on the Display page.
- **A short hitch when you enter another area** is a known limit.
- **The game stands still while its window is hidden:** switch VSync off.
- **A texture pack is slow or runs out of memory:** the textures of a scene must fit in the graphics card's memory; use a
  smaller pack or switch the option off.
- **The game ignores a setting:** the row says when a change takes effect at the next start. "Set outside the launcher"
  means that an [environment variable](settings.md) sets it.
- **A button does nothing:** look at the Controls page; "Back to the defaults" there restores the original layout.

## The save

The launcher copies the save before and after each session, unless Automatic backups is off. "Restore" on the Saves
page brings a copy back and keeps a copy of the present save first.

## Reporting a problem

Say what you did, what happened and what you expected, and add:

- the version on the System page of the download, or the commit you built (`git rev-parse --short HEAD`), your distribution, graphics card and driver version
- the settings that differ from the defaults
- the message the launcher shows, and the lines of `game.log` that start with `error:` or `stop reason`

**Never attach** the whole `game.log`, disc images, extracted files, save states, game modules, pictures or
sound of the game. They contain the game's own data; the log holds addresses and text of the game.
