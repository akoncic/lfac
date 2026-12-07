# Security

LFAC readers parse files from untrusted sources, so memory-safety and
denial-of-service bugs in the library and tools are treated as security issues.

## Reporting a vulnerability

Please do not open a public issue for a suspected vulnerability.

Report it through GitHub's private vulnerability reporting: on the repository
page, open the **Security** tab and choose **Report a vulnerability**. Only the
maintainers see the report.

Include what you can of:

- the version or commit you tested,
- the file or input that triggers the problem, or a description of how to
  build one,
- what happens (a crash, a sanitizer report, a hang, wrong output),
- the platform and compiler.

You will get an acknowledgement within a week. This is a small project with no
fixed release schedule, so there is no promised time to a fix, but reports are
looked at in the order of their severity. You will be credited in the release
notes unless you ask not to be.

## What is in scope

- `liblfac`: the reader, the writer, the metadata, text and protection code.
- The command-line tools in `tools/`.
- A flaw in the format itself, for example in the protection construction of
  section A.6 of the specification.

## What is not

- Bugs in the vendored libraries (libopus, Zstandard, xxHash, tiny-AES-c).
  Report those upstream. If the way this project uses one of them is the
  problem, that is in scope.
- The benchmark harness in `bench/` and the test generators in `tests/gen/`.
  They are development tools and are not meant to run on untrusted input.
  Ordinary bug reports for them are welcome.

## Known limits of the protection code

These are documented and are not vulnerabilities to report:

- The file carries no value to check a key against. A wrong key decrypts to
  noise (A.6).
- The AES implementation, tiny-AES-c, uses S-box table lookups indexed by
  secret data and is not constant-time. A product that decrypts on a device
  where an attacker can observe timing or cache behavior should substitute the
  platform's AES.
- Key delivery and licensing are outside the format.

## Supported versions

Fixes go into the latest release. Older releases are not patched.
