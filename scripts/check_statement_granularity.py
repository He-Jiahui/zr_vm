#!/usr/bin/env python3
"""Review long ZR statements and lines containing multiple simple statements."""

from __future__ import annotations

import argparse
import re
import sys
from bisect import bisect_right
from dataclasses import dataclass
from pathlib import Path
from typing import Iterator

from check_condition_chains import STDIN, collect_files, read_source, tokens


DEFAULT_MAX_UNITS = 100
HEADERS = {"if", "while", "for", "switch", "using"}


@dataclass(frozen=True)
class Statement:
    line: int
    column: int
    end_line: int
    kind: str
    units: int
    packed: bool


def statements(source: str) -> Iterator[Statement]:
    """Measure token spans, not physical line lengths or entire block bodies."""
    starts = [0] + [m.end() for m in re.finditer("\n", source)]
    braces = []
    previous = first = ""
    start = units = last_simple_end = 0
    for token, offset in tokens(source):
        boundary = False
        if token == "{":
            # Keep object literals, destructuring and ${...} in the outer span.
            literal = source[offset] == "$" or previous in (
                "=", "(", "[", ",", ":", "?", "return", "let", "var",
            )
            braces.append(literal)
            boundary = not literal
        elif token == "}":
            boundary = not braces or not braces.pop()
        elif token == ";":
            # The two separators in a C-style for header are not statements.
            boundary = first != "for"

        if boundary:
            simple = token == ";"
            if units and (simple or (token == "{" and first in HEADERS)):
                line = bisect_right(starts, start)
                end = bisect_right(starts, offset)
                yield Statement(line, start - starts[line - 1] + 1, end,
                                "simple" if simple else first, units,
                                simple and line == last_simple_end)
                if simple:
                    last_simple_end = end
            units = 0
            first = ""
        elif units or token != "else":
            # Start an else-if at its own condition, not at the preceding else.
            if not units:
                first, start = token, offset
            units += 1
        previous = token


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__,
        epilog="Advisory only: exit 0 after a completed scan, 2 for input errors.",
    )
    parser.add_argument("paths", nargs="*", type=Path, help=".zr files or directories (recursive)")
    parser.add_argument("--generated", action="append", default=[], type=Path, metavar="PATH",
                        help="generator output file, directory, or - for stdin (repeatable)")
    parser.add_argument("--max-units", type=int, default=DEFAULT_MAX_UNITS,
                        help="review statements above this many lexical units (default: %(default)s)")
    parser.add_argument("--show-packed", action="store_true",
                        help="list additional statements sharing a line, not just their count")
    args = parser.parse_intermixed_args()
    if not args.paths and not args.generated:
        parser.error("supply a source path or --generated PATH")
    if args.max_units < 1:
        parser.error("--max-units must be positive")

    long_count = packed_count = 0
    try:
        files = collect_files(args.paths)
        generated = collect_files(args.generated, generated=True)
        files.update(generated)
        for key, path in sorted(files.items(), key=lambda item: item[1]):
            label = "<stdin>" if path == STDIN else str(path)
            origin = "generated " if key in generated else ""
            for stmt in statements(read_source(path, key in generated)):
                reasons = []
                if stmt.units > args.max_units:
                    long_count += 1
                    reasons.append(f"{stmt.units} units (review above {args.max_units})")
                if stmt.packed:
                    packed_count += 1
                    if args.show_packed:
                        reasons.append("another statement on this line")
                if reasons:
                    print(f"{label}:{stmt.line}:{stmt.column}: {origin}{stmt.kind} "
                          f"through line {stmt.end_line}: {', '.join(reasons)}")
    except (OSError, ValueError) as error:
        print(f"{parser.prog}: {error}", file=sys.stderr)
        return 2
    print(f"Reviewed {len(files)} source(s) ({len(generated)} marked generated): "
          f"{long_count} long, {packed_count} packed. Advisory only.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
