#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

"""Reject standalone discarded synchronization calls in shared emulation code."""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
# Limit this lint to standalone statements, including explicit void casts.
# Nested expressions and helper calls require ordinary code review.
CALL = re.compile(
    r"(?:^|[;{}])\s*(?:(?:\(\s*void\s*\)|static_cast\s*<\s*void\s*>\s*\()\s*)?"
    r"(?P<name>osal_(?:mutex|condvar|semaphore)_\w+)\s*\("
)
COMMENTS = re.compile(r"//[^\n]*|/\*.*?\*/", re.S)


def discarded(source: str):
    source = COMMENTS.sub(lambda m: "\n" * m[0].count("\n"), source)
    for match in CALL.finditer(source):
        yield source.count("\n", 0, match.start("name")) + 1, match["name"]


def main() -> int:
    failures = 0
    paths = sorted((ROOT / "src/common").glob("emulated_*.inl"))
    if not paths:
        sys.exit("Missing shared emulation sources")
    paths.append(ROOT / "src/common/osal_c.cpp")
    for path in paths:
        for line, name in discarded(path.read_text()):
            print(f"{path.relative_to(ROOT)}:{line}: discarded {name} result", file=sys.stderr)
            failures += 1
    return int(bool(failures))


if __name__ == "__main__":
    sys.exit(main())
