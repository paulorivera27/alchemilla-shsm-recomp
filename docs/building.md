# Building

## Dependencies

- Tools: CMake 3.25 or newer, Ninja, clang, lld, pkg-config, curl, Git and Python 3; for a profile build also
  `llvm-profdata`.
- Libraries: SDL3, libxxhash, GoogleTest, abseil, zlib, zlib-ng 2.1 or newer, libpng, FreeType, SQLite 3 and zstd.
- Downloaded into `build/` by the first configure: Aurora's prebuilt Dawn package, imgui, RmlUi and Tracy.
- Downloaded into `build/` when a disc is extracted: `nodtool`.
- For some scripts in `tools/`: the Python packages capstone and Pillow.

## Steps

1. Put your disc image in `private/`.
2. Extract the disc: `scripts/extract-disc.sh`. The build does this by itself when the files are missing.
3. Build: `scripts/build-linux.sh`. It applies `patches/`, installs the commit guard, translates and compiles the game
   and builds the runner and the launcher.
4. Put the map files of your copy of the game in `private/maps/`; the runner does not start without the required ones.
   `tools/sdk_symbols` builds a first symbol map from the extracted `main.dol`, and
   [Running the game directly](running.md#files-the-runner-reads) lists every file.

The header of `scripts/build-linux.sh` lists its options.

## Game modules

The build makes the level 3 game module in `build/linux-x86_64/modules-o3` (`MODULES=3` in `scripts/build-linux.sh`);
`MODULES="0 3"` also makes the level 0 module in `build/linux-x86_64/modules`, and `MODULES=0` only that one, for a
faster first build. Level 3 runs several times faster and gives the same results in every mode, the shadow comparison
included. The runner takes level 3, or level 0 with a note when no level 3 module was built, and prints the level the
module's build manifest records. A level 3 module recorded by an earlier build is still taken after a later `MODULES=0`
build. `--module` overrides the choice.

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

## Tests

```sh
scripts/run-tests.sh
```

This builds and runs the unit tests, Aurora's graphics FIFO tests and the self-test of the commit guard. The tests use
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
cmake --build build/sanitize --target thawmere-tests
ctest --test-dir build/sanitize -L thawmere --output-on-failure
```
