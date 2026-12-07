# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""Build an LFAC file from a packaging input.

Usage: python tests/gen/gen.py <input-directory> <output-file>

Exit status: 0 on success, 2 if the input was rejected, 1 on any other
error. A rejection prints its class from docs/packaging-input.md and the
reason.
"""

import sys

from lfacgen import Rejected, build


def main(argv):
    if len(argv) != 3:
        print(__doc__.strip(), file=sys.stderr)
        return 1
    try:
        data = build(argv[1])
    except Rejected as e:
        print("rejected, %s" % e, file=sys.stderr)
        return 2
    with open(argv[2], "wb") as f:
        f.write(data)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
