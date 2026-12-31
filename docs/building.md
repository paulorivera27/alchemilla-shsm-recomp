# Building

## Dependencies

The [README](../README.md#dependencies) lists the tools and libraries, which of them are optional, and the command that
installs them on each Linux distribution.

- Every build contains Vulkan and OpenGL; the game chooses when it starts.
- Downloaded into `build/` by the first configure: Aurora's prebuilt Dawn package, imgui, RmlUi and Tracy; also SDL3,
  zlib-ng and fmt when the system has none or an older one. After installing one of these three from your distribution,
  delete `build/linux-x86_64/CMakeCache.txt` to use it.
- Downloaded into `build/` when a disc is extracted: `nodtool`.

## Building from the command line

Everything runs from the repository's folder. `<disc ID>` is the ID the game's disc carries; step 2 prints it.

1. Get the source with its submodules:

   ```sh
   git clone https://github.com/paulorivera27/alchemilla-shsm-recomp.git alchemilla
   cd alchemilla
   scripts/get-submodules.sh
   ```

2. Put your disc image in `private/` and extract it:

   ```sh
   mkdir -p private
   cp /path/to/your/image.rvz private/
   scripts/extract-disc.sh --id      # prints the disc ID
   scripts/extract-disc.sh           # writes private/extracted/<disc ID>
   ```

   An image can also stay where it is: `scripts/extract-disc.sh /path/to/your/image.rvz`. The build extracts the image
   in `private/` by itself when the files are missing.

3. Build:

   ```sh
   scripts/build-linux.sh
   ```

   The script applies `patches/`, installs the commit guard, configures `build/linux-x86_64`, builds the recompiler, the
   runner and the launcher, and then translates the game and compiles it into the game module. It can be run again at
   any time; only what changed is built.

4. Start the launcher, or the runner without it:

   ```sh
   build/linux-x86_64/launcher/alchemilla-launcher
   ALCHEMILLA_GX=aurora build/linux-x86_64/native/alchemilla-native
   ```

## Build parameters

`scripts/build-linux.sh` takes no arguments. Environment variables set what it builds:

| Variable | Default | Effect |
|---|---|---|
| `MODULES` | `3` | Game modules to build: `3` (optimised), `0` (unoptimised, a faster first build) or `"0 3"` for both. See [Game modules](#game-modules) |
| `MARCH` | `native` | Processor to build for, as in the compiler's `-march`. A build for `native` can fail to run on another computer |
| `TOOLCHAIN` | `clang` | Compiler of the game module: `clang` or `gcc`. `gcc` builds without link-time optimisation and without a profile |
| `PGO` | `1` | `1` uses the recorded profile when it matches, `0` ignores it |
| `KEEP_MODULES` | `2` | Builds of the game module kept for each level, 1 or more; older ones are deleted. One takes about 1.2 GB |
| `TARGETS` | `dolrecomp alchemilla-native alchemilla-launcher` | CMake targets to build before the game module, which needs `dolrecomp` |
| `CC`, `CXX` | `clang`, `clang++` | Compilers of the runner and the launcher; they count for a new build directory |

```sh
MODULES=0 scripts/build-linux.sh                    # quick first build
PGO=0 KEEP_MODULES=1 scripts/build-linux.sh         # no profile, keep one module build
```

After a change to the code of the runner or the launcher, CMake can build just that part:

```sh
cmake --build build/linux-x86_64 --target alchemilla-native alchemilla-launcher
```

Everything the build makes is in `build/`; without that folder the next build starts from nothing.

## Other scripts

| Command | Purpose |
|---|---|
| `scripts/extract-disc.sh [--id] [IMAGE]` | Extracts a disc image to `private/extracted/<disc ID>`; `--id` only prints the ID. `ALCHEMILLA_DATA` names another folder than `private/`. Without `IMAGE` it takes the first image in `private/` (`.rvz`, `.wia`, `.iso`, `.wbfs`, `.ciso`, `.gcz`, `.nfs`). `NODTOOL` names the `nodtool` to use; without it the one on the `PATH` is used, or one is downloaded and checked. Exit status 1: a problem with the image or the copy; 3: no `nodtool` |
| `scripts/release-linux.sh OUTPUT` | Builds the programs for every x86-64 computer in an Ubuntu 24.04 container and makes the [download](#the-download). `CONTAINER` names the container program, by default `podman` |
| `scripts/package-linux.sh OUTPUT` | Puts the built programs and all they need into one folder; part of `release-linux.sh` |
| `scripts/appimage.sh PACKAGE OUTPUT` | Packs such a folder into one file; part of `release-linux.sh` |
| `scripts/module-profile.sh make` | Records a profile of the game for the next build. Variables: `MARCH`, `TRAIN` (the training script, by default `private/pgo/train.sh`) and `OUT` (the build directory) |
| `scripts/module-profile.sh flags` | Prints the compiler flags of the recorded profile, or why there is none that matches |
| `scripts/run-tests.sh` | Builds and runs all tests; `BUILD` names another build directory |
| `scripts/get-submodules.sh` | Downloads the submodules the build needs, without the large ones of RecompCore; run it again after a pull that moved one |
| `scripts/apply-patches.sh` | Applies `patches/` to the submodules; part of every build |
| `scripts/check-updates.sh [SUBMODULE...]` | Lists newer versions of the submodules and the patches that still fit them; changes nothing. See [Updating](updating.md) |
| `scripts/ci-packages.sh` | Installs the packages for the checks on GitHub, on Ubuntu 26.04; needs root |
| `scripts/install-hooks.sh` | Installs the commit guard; part of every build |
| `scripts/legal-check.sh [--staged \| --all \| --history \| --message FILE]` | Runs the commit guard on the staged files (default), the tracked files, the whole history or a commit message |

`scripts/module-build.sh` is a helper of the build and profile scripts, and `scripts/prepare-game.sh` one of the
download. Neither is meant to be called by hand.

### The download

`scripts/release-linux.sh OUTPUT` needs podman or docker, a network connection and none of the game's files. It builds
from the files Git knows and refuses a tree with changes; `DIRTY=1` allows them for a test. The result holds the
launcher, the runner, the recompiler, clang, lld, the libraries they need, the maps and the licence texts, but no game
module: the launcher makes that on the player's computer. `nodtool` is downloaded there too. Publish the AppImage
together with the three source archives and `SHA256SUMS`.

The programs look for `share/alchemilla/packaged` beside their folder; when it is there, they use the files of the
package and the player's data folder in place of the source tree. Its content identifies the parts that make a game
module: when one of them changes, the module is made again.

The flags are those of a normal build, except that a package compiles without link-time optimization. In a recorded play
its 21 compared pictures were identical to those of a normal build.

Smaller functions (`DOLRECOMP_C_CHUNK_INSTRUCTIONS`) compile faster, because the time and the memory a compiler needs
grow faster than the size of a function: with 1024 instructions the largest compiler process in a sample took 188 MB in
place of 775 MB. They are not used, because the game then no longer runs exactly in step with a normal build.

| Functions of | Processor time to compile the same code | Processor time of the game, compared with a normal build |
|---|---|---|
| 4096 instructions (used) | 100 % | +2 % in recorded play, +4 % in menus and films |
| 1024 instructions | 33 % | +3 % and +5 % |
| 512 instructions | 26 % | +5 % and +4 % |

Measured on one computer without a window. With 1024 none of the 21 compared pictures was identical: in one scene they
were one picture late and otherwise practically the same, in later scenes the film grain, which is random, and the
position of a moving camera differed slightly. No drawing fault was seen. One track of the compared sound began one step
of the game (15 ms) later. `-O2` and `-mllvm -disable-licm-promotion` saved no compiling time.

### Symbol map builder

A normal build does not need it: the symbol map of the USA release is in `maps/`.

```sh
python3 tools/sdk_symbols/build_map.py --id <disc ID> --dol private/extracted/<disc ID>/sys/main.dol \
  --decomps /path/to/decompilations
```

| Option | Effect |
|---|---|
| `--id ID` | Disc ID used in the names of the output files (required) |
| `--dol FILE` | The game's executable (required) |
| `--decomps DIR` | Folder with the reference projects (required, here or in `SDK_DECOMPS`) |
| `--out DIR` | Output folder instead of `private/maps` |

It writes `<disc ID>.map` and a coverage report, and replaces a map with that name. The runner reads `maps/`; give it
another map with `--map`.
[Its own page](../tools/sdk_symbols/README.md) describes the method and the reference projects it reads.

### The programs

The launcher takes `--window`, which opens its own window at once, and `--runner FILE`, which starts another build of
the runner; [Launcher](launcher.md) says more. The options of the runner are in
[Running the game directly](running.md), and the environment variables of both in [Settings](settings.md).

## Game modules

The build makes the level 3 game module in `build/linux-x86_64/modules-o3` (`MODULES=3` in `scripts/build-linux.sh`);
`MODULES="0 3"` also makes the level 0 module in `build/linux-x86_64/modules`, and `MODULES=0` only that one, for a
faster first build. Level 3 runs several times faster and gives the same results in every mode, the shadow comparison
included. The runner takes level 3, or level 0 with a note when no level 3 module was built, and prints the level the
module's build manifest records. A level 3 module recorded by an earlier build is still taken after a later `MODULES=0`
build. `--module` overrides the choice.

The level 3 module can be optimised with a profile of the game running, which can lower the CPU time a little. The
profile comes from your copy of the game, so it is made on your machine and stays in `private/pgo/`:

```sh
scripts/build-linux.sh             # builds the tools the next step needs
scripts/module-profile.sh make     # instrumented build, training runs, profile
scripts/build-linux.sh             # builds the module with the profile
```

`module-profile.sh make` runs `private/pgo/train.sh`, which you write: a shell script that starts the runner with
`--module "$MODULE"` one or more times over typical play (for example with `--retraces N` and `ALCHEMILLA_PAD`) and lets
every run end by itself. It must return 0; a run stopped by `--retraces` or `--limit` exits with 1, so check its `stop
reason` line instead. Later builds use the profile while the game, the recompiler and its settings, the compiler and
`MARCH` stay the same. Without a matching profile the build makes the module without one and prints why. `PGO=0`
ignores the profile.

## Tests

```sh
scripts/run-tests.sh
```

This builds and runs the unit tests, Aurora's graphics tests and the self-test of the commit guard. The tests use
synthetic data and need no game files.

## Commit guard

`scripts/install-hooks.sh` makes every commit and push run `scripts/legal-check.sh`, which refuses game data, output
derived from the game, keys and restricted names. The build installs it too. `tests/legal-check/selftest.sh` proves that
it rejects what it should.

## Static analysis and sanitizers

`.clang-tidy` holds the checks for the code in `native/` and `launcher/`:

```sh
ninja -C build/linux-x86_64 -t compdb > /tmp/compile_commands.json
clang-tidy -p /tmp native/boot.c
```

The unit tests also run with the address and undefined behaviour sanitizers, in a build directory of their own:

```sh
FLAGS="-O1 -g -fsanitize=address,undefined -fno-sanitize=vptr,alignment"
cmake -S . -B build/sanitize -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DBUILD_TESTING=OFF \
  -DGAME_DISC_ID=<disc id> -DCMAKE_C_FLAGS="$FLAGS" -DCMAKE_CXX_FLAGS="$FLAGS"
cmake --build build/sanitize --target alchemilla-tests
ctest --test-dir build/sanitize -L alchemilla --output-on-failure
```
