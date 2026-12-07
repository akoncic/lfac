# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""The one way a writer refuses a packaging input."""

# The three rejection classes of docs/packaging-input.md. Both writers must
# reject exactly the same inputs. The class is carried so that a test can
# say why an input was refused, but agreement between writers is judged on
# accept or reject alone.
SCHEMA = 1           # the input breaks packaging-input.md
UNREPRESENTABLE = 2  # a value does not fit its field in the addendum
RULE = 3             # the file would fail an A.15 rule the writer evaluates


class Rejected(Exception):
    def __init__(self, cls, reason):
        super().__init__("class %d: %s" % (cls, reason))
        self.cls = cls
        self.reason = reason
