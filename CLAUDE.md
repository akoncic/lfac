# LFAC reference implementation

C11 library (`liblfac`), seven command-line tools, a conformance checker and a test suite for
LFAC, a container for long-form Opus audio. The format is specified in
`docs/lfac-addendum-a.md`. Section references in code and docs (A.6, A.11) point into it.

## Commands

```bash
cmake --preset dev && cmake --build --preset dev   # Debug build in build/dev
ctest --preset dev                                 # all tests, about 3.5 minutes
cmake --preset asan && cmake --build --preset asan && ctest --preset asan   # what CI runs, about 6 minutes
cmake --preset release && cmake --build --preset release                   # optimized, as packaged
```

The Python tests need `.venv` at the repository root:

```bash
python3 -m venv .venv && .venv/bin/python -m pip install --require-hashes -r tests/gen/requirements.txt
```

Run one Python test module, class or test (from `tests/gen/`):

```bash
cd tests/gen && LFAC_TOOLS_DIR=../../build/dev/tools LFAC_TEST_TOOLS_DIR=../../build/dev/tests/tools \
  ../../.venv/bin/python -m unittest test_reader            # or test_reader.ClassName.test_name
```

Without those two variables the tests that drive the C tools skip silently. A run that
reports OK with many skips has not tested the C code.

Run one C unit test: `ctest --preset dev -R test_varint`.

`gen_unit` is the whole Python suite as a single ctest entry and takes most of the time. While
iterating, run the one module you need and leave the full run for the end.

## Layout

| Path | What |
|---|---|
| `include/lfac/` | Public API. Comments are Doxygen (`/** */`, `/**< */`) |
| `src/` | `liblfac`. One file per section or concern (`header.c`, `seek.c`, `chunk.c`, `protect.c`) |
| `tools/` | The tools. `conform.c` holds every conformance rule. `pkginput.c` loads a packaging input. `profile_v0.h` holds every encoder tunable |
| `tests/gen/` | Python tests, and `lfacgen/`, an independent Python implementation of the writer |
| `tests/unit/` | C unit tests for internal primitives |
| `tests/golden/` | Frozen conforming files |
| `tests/fuzz/` | libFuzzer targets, also linked with a plain driver so they build everywhere |
| `bench/` | Benchmark and listening-test harness. Not part of the product |
| `third_party/` | Vendored libopus, zstd, xxHash, tiny-AES-c. Never edit in place |
| `docs/` | Specification, paper, and the documents the README lists |

## Rules that are easy to break

- **Two writers must agree byte for byte.** `src/writer.c` and `tests/gen/lfacgen/` are
  written independently from the specification. A change to what a writer emits or rejects
  goes into both, and the tests compare them.
- **Golden files are frozen.** A test failing against `tests/golden/` has found a bug or a
  format change. Never regenerate a golden to make a test pass. `goldens.py --write` refuses
  without `--rebase`, and `--rebase` needs the user's decision.
- **A format change is a specification change first.** What a conforming file is lives in
  `docs/lfac-addendum-a.md`. Changing it means editing that document, the A.15 rule table,
  `tools/conform.c`, both writers and `tests/gen/lfacgen/rules.py`. Ask before doing this.
- **A new or changed conformance rule needs an invalid file** in `tests/gen/invalid.py` that
  fails exactly that rule. `docs/conformance.md` indexes the rules and must stay in step.
- **Encoder tunables live only in `tools/profile_v0.h`.** A change to any of them changes
  `PROFILE_NAME`, because every report records it.
- **`lfacenc` never lays out container bytes.** It writes a packaging input and calls the
  same writer `lfacpack` uses.
- **The library does no I/O and has no global state.** Input comes through `lfac_source`,
  output goes through `lfac_sink`. `liblfac` does not decode Opus.
- **Every length and offset read from a file is checked before use**, and 64-bit offset
  arithmetic is checked for overflow. Readers face untrusted input.
- **`lfacenc` is optional in the build.** It needs system libsndfile, libsoxr and libebur128.
  If CMake does not find them it is skipped with a warning and the encoder tests skip.

## Code conventions

- C11 without extensions, built with `-Werror`. Four-space indent, `snake_case`, `lfac_`
  prefix on everything public. Match the file you are editing.
- Comments explain why, not what, and cite the specification section a line implements.
- Comments and documentation are plain ASCII: no em dashes, no Unicode arrows (write `->`),
  and no `+` used to mean "and". The specification and the paper are the exceptions and keep
  their mathematical symbols.
- New source files start with the two-line SPDX and copyright header the existing files carry.
- Do not add dependencies. Python uses the standard library and the hash-pinned packages in
  `tests/gen/requirements.txt`.

## Commits and versions

- **Commit messages follow Conventional Commits 1.0.0**: `<type>(<scope>): <summary>`, a
  blank line, then what changed and why. Types: `feat`, `fix`, `docs`, `test`, `refactor`,
  `perf`, `build`, `ci`, `chore`. The scope is optional and names the area: a tool
  (`lfacenc`, `lfacconform`), `lib`, `spec`, `bench`, `fuzz`. Summary in the imperative, no
  trailing period, 72 characters at most.
- A breaking change gets `!` after the type or scope and a `BREAKING CHANGE:` footer saying
  what breaks: `feat(lib)!: return a status from lfac_reader_close`.
- **The implementation follows Semantic Versioning 2.0.0.** The version is the one in
  `project(lfac VERSION ...)` in `CMakeLists.txt`, repeated as `PROJECT_NUMBER` in `Doxyfile`,
  and tagged as `vX.Y.Z`. What counts as the public interface: the API in `include/lfac/`,
  the tools' options, exit statuses and `--json` output.
  - `fix` bumps the patch version, `feat` the minor version, a breaking change the major.
  - While the version is 0.y.z, a breaking change bumps the minor version instead.
- **The format version is separate.** `LFAC_FORMAT_VERSION_MAJOR` and `_MINOR` in
  `include/lfac/lfac.h` follow A.3 of the specification: a reader rejects an unknown major,
  and minors are backward-compatible. A change to the format version is a specification
  change and needs the user's decision. Do not bump it because the implementation changed.
- Do not bump a version or create a tag unless asked. A release is a version bump commit
  (`chore(release): vX.Y.Z`) followed by the tag, which starts the release workflow.

## Documentation conventions

- State a measurement with what it was measured on: the material, the sample size, and the
  environment where that affects the number. `docs/benchmarks.md` is the model.
- When a comment or document depends on a decision, give the reason, or link to where it is
  recorded: `docs/design-notes.md`, an issue or a pull request.
- Benchmark output in `bench/results/` and listening material in `bench/listening/` are
  gitignored because they name or contain the audio they were made from. Do not commit them
  or copy their titles into tracked files.

## Things that cannot be checked locally

- Doxygen may not be installed. `Doxyfile` and `.github/workflows/docs.yml` are then
  verified only by CI.
- The fuzz preset needs a clang that ships libFuzzer. Apple's does not (see
  `tests/fuzz/README.md`).
- The release workflow runs only on a `v*` tag, and the tag must equal the version in
  `CMakeLists.txt`.
