# Contributing

Bug reports, fixes, and reports of places where the specification is unclear or
contradicts itself are all welcome. For a security problem, see
[SECURITY.md](SECURITY.md) and do not open a public issue.

## Before you start

For anything larger than a small fix, open an issue first and describe what you
want to change. That saves you from writing something that cannot be merged.

Two kinds of change need more care than the rest:

- **Format changes.** The file format is version 1.0 and is specified in
  [docs/lfac-addendum-a.md](docs/lfac-addendum-a.md). A change to what a
  conforming file is needs a change to that document, to the conformance rules
  in A.15, and to both writers. Propose it in an issue before writing code.
- **Golden files.** The files in `tests/golden/` are frozen. A test that fails
  against one has found a bug or a format change. Do not regenerate them to
  make a test pass.

## Building and testing

The README has the build steps. Before you send a change, run both of these:

```bash
ctest --preset dev
```

```bash
ctest --preset asan
```

The second builds with AddressSanitizer and UndefinedBehaviorSanitizer and is
what CI runs. A full run takes a few minutes.

If you change a parser, also run the fuzz smoke test described in
[tests/fuzz/README.md](tests/fuzz/README.md).

## What a change should include

- **A test.** A bug fix comes with a test that fails without it. A new
  conformance check comes with an invalid file in `tests/gen/invalid.py` that
  fails exactly that rule.
- **Both writers, where the bytes change.** `tests/gen/lfacgen/` is a second
  implementation of the writer in Python. The tests require it and the C
  writer to produce identical bytes. A change to one usually needs the same
  change in the other.
- **Documentation.** If behavior a user can see changes, update the tool's
  usage text and the document that describes it.

## Code style

- C11 without compiler extensions. The code builds with `-Werror` under the
  project's warning set. Do not silence a warning with a cast you cannot
  explain.
- Follow the style of the file you are editing. There is no formatter
  configuration, so match what is there: four spaces, braces on the function's
  own line for function bodies, `snake_case` names, an `lfac_` prefix on
  everything public.
- The library has no global state and does no I/O of its own. Input comes
  through `lfac_source` and output goes through `lfac_sink`.
- Every length and offset read from a file is checked before it is used.
  Arithmetic on 64-bit offsets is checked for overflow.
- Comments say why, not what. Cite the specification section (A.6, A.11) where
  a line implements a rule. Keep comments in plain ASCII.
- Python in `tests/gen/` and `bench/` uses the standard library and the pinned
  packages in `tests/gen/requirements.txt`. Adding a dependency needs a reason.

## Commits and pull requests

- One logical change per pull request.
- Commit messages follow [Conventional Commits](https://www.conventionalcommits.org/en/v1.0.0/):
  `<type>(<scope>): <summary>`, a blank line, then what changed and why. For
  example `fix(lfacdec): clamp the gain at the true-peak ceiling`. Mark a
  breaking change with `!` and a `BREAKING CHANGE:` footer.
- The implementation is versioned with [Semantic Versioning](https://semver.org/spec/v2.0.0.html).
  The file format has its own version, defined in the specification. Do not
  change either version in a pull request unless a maintainer asks.
- New source files start with the SPDX header the existing files carry.

## Licence of contributions

The project is under the Apache License 2.0. As section 5 of the licence says,
anything you submit for inclusion is licensed under the same terms unless you
state otherwise. There is no separate contributor agreement to sign.
