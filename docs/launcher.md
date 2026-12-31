# Launcher

The launcher shows the settings, the save backups and the save states, and starts the game.

```sh
build/linux-x86_64/launcher/alchemilla-launcher
```

It starts the runner with the variables of the settings you changed. The game boots as from the disc and runs behind the
pages Play, Display, Graphics, Audio, Controls, System and Saves, without input, until you choose Play; the launcher
loads a save state only when you choose one on the Saves page (it drops `ALCHEMILLA_STATE_LOAD`). The pages work with
the mouse, the keyboard (arrow keys, Enter, Escape, Page Up and Page Down) and a gamepad (directional pad or left stick,
lower button, right button, shoulder buttons). Up and down go from line to line, left and right from button to button in
a line, and Tab visits every button. "Quit the game" ends the launcher too.

Without the game's files the same window shows the pages alone, with the import of the disc image on the Play page. Once
the files are there, the game starts behind the pages in that window. Settings changed meanwhile count for it, except
window size, graphics system and texture filtering, whose rows say that they count from the next start. "Quit", or closing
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
  earlier files as they were. The script's output is in `$XDG_STATE_HOME/Alchemilla/disc.log`. The
  revision of the disc is not checked, and without any maps or compiled game any disc is taken. In a source tree the
  compiled game is built from the files with `scripts/build-linux.sh`.
- **Preparing the game:** the download goes on after the copy and makes the game module with the compiler it contains
  (`scripts/prepare-game.sh`), with one compiler for each processor thread and 700 MB of free memory. When this was
  cancelled or failed, or after a change of the processor or of the parts that make the module, the Play page offers
  "Prepare the game". The download keeps the game's files, the module and the first disc image it offers in
  `$XDG_DATA_HOME/Alchemilla/game` in place of `private/` and `build/`.
- **Letters and sound of your own game:** with `<disc ID>.font-layout` and `<disc ID>.sound-layout` in `maps/`,
  the pages show the letters of your extracted game, and the end of an import plays one of its sounds while frost grows
  over the window and the texts change to those letters. Both are read into memory at each start; nothing of them is
  written to disk or part of this repository. Without the two layout files the pages keep their usual font and stay
  silent. `launcher/disc_data.hpp`, `launcher/disc_font.hpp` and `launcher/disc_sound.hpp` describe them.
- **Menu in the game:** Escape or a gamepad's Guide button pauses the game and shows the same pages over it; Resume,
  Escape, Guide or the gamepad's right button go on with the game. Display mode, VSync, the FPS counter, render size,
  output scaling, field of view, shadow resolution, multisampling, anti-aliasing, sharpening, gamma, film grain, the
  texture pack and the volume change at once. The other settings of the game are saved and count from its next start,
  which their rows say; "Restart the game" on their page does that. Those of the Saves page count when the game ends.
  F11 also changes the display mode shown there, which is saved with the next change. "Restore" on the Saves page closes
  the game, puts the copy back and starts the game again; "Back up now" is only in the launcher's own window
  (`--window`). The launcher switches the menu on with `ALCHEMILLA_MENU=start` (`1` from its own window), unless that
  variable is already set.
- **Save states:** the Saves page lists the slots with the time of each state, and the state a slot held before
  ("Slot 1, previous"). Load goes on from a state: in the game, from the pages before you choose Play, and in the
  launcher's own window, which starts the game for it. Delete removes its file. Save is there once you play, for each of
  the nine slots. In the game, saving or loading a slot makes it the current one for F5 and F8; loading a state from
  before does not. See [Save states](settings.md#save-states).
- **Controls:** the page changes the profiles `keyboard` and `gamepad` of the bindings file (`ALCHEMILLA_INPUT`, else
  `input.ini`; see [Controls](controls.md)), and a running game takes a change at once. "Motions on the back" and
  "Tilt on the back" are layouts for a gamepad whose back buttons act as the stick clicks; the page says what they
  do. The two lists name what each button does; select
  a line to change, add or remove its button, and a button in use offers a swap. On a gamepad a button pressed with the
  motion button held becomes a pair. Pointer: Automatic, Gamepad only (`pointer = none` for the keyboard profile) or
  Mouse only (the same for the gamepad profile). Only the lines of a change are written; the rest of the file stays, and
  a value equal to the default has no line. A profile with another device or extension can only be changed in the file.
- Each setting of the other pages stands for one variable in [Settings](settings.md). A variable that is already set in the
  environment wins and is shown as such. A setting you never changed sets no variable, so the runner's default counts.
- The settings are in `$XDG_CONFIG_HOME/Alchemilla/settings.ini` (else `~/.config/Alchemilla/settings.ini`). A value
  that is not valid is reported on stderr and the default used. The controller bindings stay in `input.ini`.
- The presets of the Graphics page set the render size, the output scaling and the texture filtering, nothing else,
  except that Original also switches multisampling, anti-aliasing, sharpening and the texture pack off, sets the shadow
  resolution to automatic, shows all of the film grain and sets the field of view back to 100: Original 480p, smooth,
  4x; Standard (the default) 1080p, smooth, 16x; High 1440p, area, 16x; Ultra 2160p, area, 16x.
- **Texture pack:** with the option on, pictures in the folder `$XDG_DATA_HOME/Alchemilla/textures` (else
  `~/.local/share/Alchemilla/textures`, made the first time) are shown in place of the game's own textures. "Open the
  texture folder" on the Graphics page shows it in your file manager. Subfolders and links to folders count too. The
  files are PNG or DDS and have the names Dolphin gives its texture dumps, `tex1_<width>x<height>_<hash>_<format>`,
  with `_m` after the size or not, and for a texture with a palette a second hash before the format; the size is that
  of the original, the picture can be larger. The smaller versions of a texture for surfaces far away are in the same
  DDS file or in files with `_mip1`, `_mip2` and so on after the name; without them a large picture can flicker in the
  distance. The files are read while the game runs: until one is ready the original is shown. Where a file cannot be
  used the original stays, and up to 20 such files are reported on stderr. The textures of a scene must fit in the
  memory of the graphics card. Switching the option off and on reads the folder again. Textures the game draws itself
  while it runs, and movies, stay as they are. Some packs remove the film grain with a blank picture; the game's own
  grain is drawn then, so that the Film grain option keeps working, and the row in the game's menu says so once the
  grain has been drawn. A pack with a grain of its own is used as it is. The game reads parts of its picture back, so
  with other textures small random things, such as where a snowflake is, can differ. No pack is part of this
  repository.
- The runner's output goes to `$XDG_STATE_HOME/Alchemilla/game.log` (else `~/.local/state/Alchemilla/game.log`); the log
  of the run before is kept as `game.log.previous`.
- **Backups:** the game's save folder is copied before the game starts and after it closes, unless it has not changed
  since the newest copy. The copies are in the folder `backups` beside the save storage (see `ALCHEMILLA_NAND` in [Settings](settings.md)), by default
  `~/.local/share/Alchemilla/backups`, with names in UTC. The 10 newest automatic copies are kept (the number is a setting);
  copies made with "Back up now" are never removed. A copy is compared with the save before it gets its name; a save that
  cannot be read makes no copy and removes none. Restoring first copies the present save and then replaces it in one
  step, and is refused while the runner runs or another program has the save storage open. A runner started from a terminal makes no backups.
