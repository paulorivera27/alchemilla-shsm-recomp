# Running the game directly

The runner can be started without the launcher. This page lists its options, the files it reads and their formats.

```sh
build/linux-x86_64/native/alchemilla-native [--game <extracted dir>] [--module <g*_recomp.so>] \
  [--map FILE] [--verified-map FILE] [--ax-layout FILE] [--kpad-layout FILE] \
  [--mesh-layout FILE] [--limit N] [--retraces N]
```

| Option | Effect |
|---|---|
| `--game <dir>` | The extracted game files (see [Files the runner reads](#files-the-runner-reads)) |
| `--module <file>` | The recompiled module to run; overrides the choice the build recorded |
| `--map FILE` | The symbol map |
| `--verified-map FILE` | The verified map, which overrides the symbol map |
| `--ax-layout FILE` | The audio layout descriptor |
| `--kpad-layout FILE` | The controller tuning layout |
| `--mesh-layout FILE` | The mesh layout |
| `--limit N` | Dispatch limit (decimal, or hexadecimal with `0x`; anything else ends the start with exit status 2) after which the run stops (default 200000000; none in a play session, which a window run with `ALCHEMILLA_NAND` set also is when nothing else rules it out); giving it also rules out a play session (see `ALCHEMILLA_NAND` in [Settings](settings.md)) |
| `--retraces N` | Stops the run at the N-th signalled retrace (same number forms as `--limit`), so runs of different module builds end at the same retrace; without `--limit` there is then no dispatch limit. Giving it also rules out a play session (see `ALCHEMILLA_NAND` in [Settings](settings.md)) |

The run is headless unless `ALCHEMILLA_GX=aurora` is set, and prints a report when it stops: stop reason, call stack and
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
ALCHEMILLA_GX=aurora ALCHEMILLA_INPUT=private/input.ini build/linux-x86_64/native/alchemilla-native
```

Without `ALCHEMILLA_INPUT` the bindings file is read from, and on the first start written to, your configuration folder.

## Files the runner reads

Without options the runner takes these. `<disc ID>` is the game's disc ID. The files in `maps/` are part of this
repository and fit the USA release. In the download, `private/` and `build/` stand for `~/.local/share/Alchemilla/game`
and `build` in it.

| File | Default | Option | Notes |
|---|---|---|---|
| Game files | `private/extracted/` | `--game` | The extracted game |
| Module | The one the build recorded (level 3, or level 0 with a note when no level 3 module was built) | `--module` | See [Building](building.md#game-modules) |
| Symbol map | `maps/<disc ID>.map` | `--map` | `address size name` per line, made with `tools/sdk_symbols` |
| Verified map | `maps/<disc ID>.verified.map` | `--verified-map` | Same format; overrides the symbol map |
| Audio layout descriptor | `maps/<disc ID>.ax-layout` | `--ax-layout` | Required: when it is missing, a check of the native audio library fails or the native AI library cannot start, the runner stops with exit code 2 and the reason. Format: `native/rvlax_layout.h` |
| Graphics layout descriptor | `maps/<disc ID>.gx-layout` | none | Required with `ALCHEMILLA_GX=shadow` and with `ALCHEMILLA_GX=aurora` (the native video library needs its three render mode keys, and the by-name mode more); the headless run does not read it. Format: `native/gx_layout.hpp`; the names of the required keys are in `native/gx_layout.cpp` |
| Controller tuning layout | `maps/<disc ID>.kpad-layout` | `--kpad-layout` | Read when the controller library starts; format below |
| Mesh layout | `maps/<disc ID>.mesh-layout` | `--mesh-layout` | Needed for native vertex skinning; without a valid one the game skins its meshes and the report says why; format below |
| Skip intro list | `maps/<disc ID>.skip-intro` | none | Read with `ALCHEMILLA_SKIP_INTRO=1`; format below |

## Skip intro list

`ALCHEMILLA_SKIP_INTRO` changes a few words of the loaded game before it starts. Each line is `address value`, in
hexadecimal; `#` starts a comment. Every address must be a multiple of 4 in main memory (MEM1). One line is
`check checksum`: the 64-bit FNV-1a checksum, in hexadecimal, of the bytes at these addresses before the change, in the
order of the lines. On any fault nothing is changed, the intro stays, and stderr gives the reason.

## Controller tuning layout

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

## Mesh layout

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
