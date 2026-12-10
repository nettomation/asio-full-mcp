# Copyright 2026 Ocenasek Labs, s.r.o.
# SPDX-License-Identifier: Apache-2.0

"""Checks that code snippets in Markdown files are copied from real files.

A snippet is a fenced code block right after a marker line

    <!-- snippet: examples/standalone/hello_plugin.cpp -->

and must appear verbatim (as one contiguous excerpt) in that file, so the
README shows code that CI compiles and tests. Usage:

    python3 .github/scripts/check_snippets.py README.md [more.md ...]

Exit code 0 when every snippet matches, 1 otherwise (and when a file has no
snippet markers at all, so a renamed marker can't silently disable the check).
"""

import pathlib
import re
import sys

MARKER = re.compile(r"^<!-- snippet: (\S+) -->\n```[^\n]*\n(.*?)^```$", re.M | re.S)


def check(markdown: pathlib.Path, root: pathlib.Path) -> int:
    text = markdown.read_text(encoding="utf-8")
    snippets = MARKER.findall(text)
    if not snippets:
        print(f"{markdown}: no snippet markers found")
        return 1
    failures = 0
    for source, code in snippets:
        path = root / source
        if not path.is_file():
            print(f"{markdown}: snippet source {source} does not exist")
            failures += 1
        elif code not in path.read_text(encoding="utf-8").replace("\r\n", "\n"):
            print(f"{markdown}: snippet from {source} differs from the file:\n{code}")
            failures += 1
        else:
            print(f"{markdown}: snippet from {source}: OK")
    return failures


def main() -> int:
    root = pathlib.Path(__file__).resolve().parents[2]
    failures = sum(check(pathlib.Path(arg), root) for arg in sys.argv[1:])
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
