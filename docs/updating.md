# Updating the third-party parts

A build never picks up a newer version by itself. Every part has one exact version, written in the repository, so the
same commit builds the same program today and next year. Moving to a newer version is a change of its own: it is
proposed, checked, and then merged by a person.

## Where the versions are

| Part | Where its version is written | How it moves |
|---|---|---|
| Aurora, RecompCore, DolRecomp | The commits of the submodules in `extern/` | Pull requests of Dependabot, or by hand |
| tomlc17 | The commit of the submodule in DolRecomp | Together with DolRecomp |
| Dawn, imgui, RmlUi, Tracy, and fmt when the system has none | Aurora's CMake files, most with a checksum | Together with Aurora, which chose versions that work together |
| SDL3 and zlib-ng, when the system has none or an older one | `cmake/sdl3.cmake` and `cmake/zlib-ng.cmake`, with checksums | By hand |
| `nodtool` | `scripts/extract-disc.sh`, with checksums | By hand |
| GitHub Actions | `.github/workflows/`, as full commit IDs | Pull requests of Dependabot |
| The libraries of the system | Not pinned; the build asks for what it needs | With the Linux distribution |

## Seeing what is newer

```sh
scripts/check-updates.sh                  # all three submodules
scripts/check-updates.sh extern/aurora    # one of them
```

It names the used and the newest version, links to the changes between them, and tries the files in `patches/` on the
newest version. It changes nothing.

On GitHub, Dependabot looks once a month (`.github/dependabot.yml`) and opens a pull request for each part that has a
newer version. The checks of the pull request apply the patches, build everything and run the tests. A patch that no
longer fits makes them fail, so the pull request stays open until somebody adapts the patches. Nothing is merged
automatically: the checks have no copy of the game, and so cannot tell whether it still looks and sounds right.

## Making an update

1. Start a branch, and move one part at a time:

   ```sh
   git switch -c update/aurora
   git -C extern/aurora stash --include-untracked      # sets the applied patches aside
   git -C extern/aurora fetch origin main
   git -C extern/aurora checkout <new commit>
   ```

   DolRecomp has a submodule of its own that moves with it: also run
   `git -C extern/DolRecomp submodule update --init --depth 1`. Then stage the move with `git add extern/<name>`;
   until then `scripts/get-submodules.sh` would take the submodule back to the version before.

2. Run `scripts/apply-patches.sh`. It applies the patches in order and stops at the first that no longer fits. Change the
   files in `extern/` so that they do what that patch did, write the patch again, and run the script again for the next:

   ```sh
   tools/re/make_patch.sh --earlier patches/aurora/NNNN-name.patch <files of the patch>
   scripts/apply-patches.sh
   ```

   Delete a patch whose change the newer version already contains.
3. Build, and run `scripts/run-tests.sh`.
4. Play the game, or replay a recorded route, and compare pictures, sound and speed with the version before.
5. Change the version table in [REUSE.md](../REUSE.md#versions-of-the-main-parts), and check there that the licences
   are still the same.
6. Commit the submodule, its patches and `REUSE.md` together.

A long way to the newest version is easier in several smaller steps, each with its own tests. The fewer patches there
are, the easier every update gets: a correction that is useful to others belongs in the project it corrects.

## Checks on GitHub

`.github/workflows/checks.yml` runs for every pull request and for every push to `main`:

| Check | What it does |
|---|---|
| Legal guard | Runs `scripts/legal-check.sh --history` on all files and commit messages |
| Build and tests | Builds the programs on Ubuntu and runs `scripts/run-tests.sh` |

- No game data is there, and none may be added: the game module is not built, and nothing the checks build is uploaded.
- The checks can only read the repository and use no secrets, so they are safe for pull requests from strangers.
- The legal guard and its list of approved files (`.github/legal-approved.txt`) are taken from the branch a pull
  request goes into, so a pull request does not approve its own files. It can still change the workflow itself: read
  every change under `.github/` and to `scripts/legal-check.sh` before merging.
- A new file that needs an approval takes two changes: first its line in `.github/legal-approved.txt` (and in
  `.git/legal-approved.txt` of your clone, which the guard reads), then the file. After pulling a
  new approval, copy its line into that local list too; only a new clone gets the list by itself.
- The guard looks at every branch, so a bad file in one branch fails the check of all pull requests.
- The check runs after a push, so it cannot keep game data off GitHub. The commit guard on your computer does that.

For the checks to count, the settings of the repository need a rule for `main` that requires a pull request and both
checks to pass.
