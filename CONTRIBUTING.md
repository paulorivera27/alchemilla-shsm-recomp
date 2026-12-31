# Contributing

Problem reports and changes are welcome. [Troubleshooting](docs/troubleshooting.md#reporting-a-problem) says what a
report needs.

## Rules

- **No game data.** No game code, disassembly, text, pictures or sound in files, commit messages, reports or
  discussions. Such files stay in `private/`, which Git ignores. Addresses and layouts belong in `maps/` only.
- **No copied code without its licence.** Name the source and the licence of code from elsewhere in
  [REUSE.md](REUSE.md). Code from a decompilation or from a console SDK cannot be accepted.
- **Clean-room parts stay clean.** Do not change a library that [REUSE.md](REUSE.md) lists as clean-room if you have
  read the disassembly or leaked source of the original.
- **Say when AI tools helped.** You are responsible for what you send, and must have read and tested it.

## Making a change

1. Read [Architecture](docs/architecture.md), and build as [Building](docs/building.md) describes. The build installs
   the commit guard; do not bypass it.
2. Keep a change to one subject, and add a test on synthetic data where behaviour changes.
3. Format C and C++ with `clang-format`; the settings are in the repository.
4. Run `scripts/run-tests.sh`. The tests need a build directory, and use no game files themselves.
5. Write a commit message that says what changed.
6. Open a pull request. GitHub runs the commit guard, builds the programs and runs the tests on it; both checks have to
   pass. [Updating](docs/updating.md) describes them, and how to move to a newer version of a third-party part.

Contributions are made under the licence of the project, GPL-3.0-or-later.
