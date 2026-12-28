# Patches

Changes to third-party code that this project needs. Nothing is committed inside a submodule:
`scripts/apply-patches.sh` applies these files to the local checkout, and `.gitmodules` sets `ignore = dirty`.

| Folder | Applied to |
|---|---|
| `moderngekko/` | `lib/ModernGekko` |
| `recompcore/` | `lib/ModernGekko/vendor/dolphin` (its RecompCore tree) |
| `dolrecomp/` | `lib/ModernGekko/vendor/dolphin/DolRecomp` |
| `aurora/` | `extern/aurora`; `0000-recompcore-fork.patch` holds the changes RecompCore had made to its copy of Aurora |

Rules:

- One change per file, named `NNNN-short-topic.patch`; files apply in name order.
- A patch carries the licence of the code it changes (`REUSE.md`) and no game data.
- The script is safe to re-run: it applies only the patches the checkout does not have yet.
- A checkout that matches no leading part of the series (neither untouched nor partly patched) stops the build and
  names the files; restore them and run again.
- Drop a patch once the fix is merged upstream and the submodule is moved past it.
