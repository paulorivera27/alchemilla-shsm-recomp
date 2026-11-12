# Thawmere

A personal, private static recompilation of a Wii game. DolRecomp translates the game's PowerPC code to C, and
that C is compiled to a native x86-64 library on your own machine. A native runner replaces the Wii SDK
functions that would reach hardware or the IOS coprocessor.

Status: early. The headless runner starts the recompiled game and runs its system start-up as far as the first
disc access; there is no disc, save, graphics, audio or input support yet.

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
| `patches/` | Fixes for third-party code (ModernGekko, DolRecomp) applied to the local checkout by `scripts/apply-patches.sh` |
| `scripts/` | Build, patch applier, disc extraction, legal guard, hook installer |
| `tests/legal-check/` | Self-test for the legal guard |
| `private/`, `build/` | Not committed (game data, notes, build output) |

## Setup

```sh
git clone --recursive <repo> && cd <repo>
scripts/install-hooks.sh        # enables the legal guard on commit and push
tests/legal-check/selftest.sh   # optional: proves the guard works
```

Put your own dump of the game in `private/`, then run `scripts/extract-disc.sh` and `scripts/build-linux.sh`.

```sh
build/linux-x86_64/native/thawmere-native [--game <extracted dir>] [--module <g*_recomp.so>] \
  [--map FILE] [--verified-map FILE] [--limit N]
```

Without options the runner takes the game extracted under `private/extracted/`, the module the build recorded and the
symbol maps `private/maps/<disc ID>.map` and `private/maps/<disc ID>.verified.map` (`address size name` per line,
built on your machine with `tools/sdk_symbols`; the second one overrides the first). It is headless and prints a
report when it stops: stop reason, call stack and every hardware register access by device.

| Variable | Effect |
|---|---|
| `THAWMERE_TRACE=<n>` | Prints the first `n` hardware register accesses and instructions run outside the module |
| `THAWMERE_CALLS=1` | Lists the distinct call targets, marking replaced ones (`THAWMERE_CALLS_RANGE=<lo-hi>` limits the range) |
| `THAWMERE_TAIL=<n>` | Prints the last `n` call targets before the stop |
| `THAWMERE_WATCH=<addr,...>` | Prints arguments and call stack on entry to each address |
| `THAWMERE_SKIP=<addr,...>` | Makes each address return 0 instead of running |
| `THAWMERE_PEEK=<addr,...>` | Prints the memory word at each address when the run ends |

## License

GPL-3.0-or-later (see `LICENSE`), matching ModernGekko and DolRecomp.
