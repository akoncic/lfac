# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""lfacgen: the Python writer of LFAC files.

A second, independent implementation of the format. It
reads a packaging input (docs/packaging-input.md) and writes the file the
addendum (docs/lfac-addendum-a.md) describes. It shares no code with
liblfac. Section references in comments (A.1, A.11, ...) point into the
addendum.
"""

from .errors import Rejected
from .writer import build

__all__ = ["Rejected", "build"]
