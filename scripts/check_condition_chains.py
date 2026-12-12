#!/usr/bin/env python3
"""Report ZR chains with more than 16 combined ||, && and ?: operators (t962u)."""

from __future__ import annotations

import argparse
import os
import re
import sys
from bisect import bisect_right
from dataclasses import dataclass, field
from pathlib import Path
from typing import Iterator


LIMIT = 16
TOKEN = re.compile(
    r"(?P<skip>\s+|//[^\n]*|/\*.*?(?:\*/|\Z))"
    r'|"(?:\\.|[^"\\])*"'
    r"|'(?:\\.|[^'\\])*'"
    r"|\w+|\?\.|\?\?|\|\||&&|=>|==|!=|<=|>=|.",
    re.DOTALL,
)
TEMPLATE = re.compile(r"\\.|`|\$\{", re.DOTALL)


def tokens(source: str) -> Iterator[tuple[str, int]]:
    """Keep original offsets. Only ${...} inside template text is code."""
    pos = 0
    template = False
    braces = []
    while pos < len(source):
        match = (TEMPLATE if template else TOKEN).search(source, pos)
        if not match:
            break
        pos = match.end()
        if match.lastgroup == "skip":
            continue
        token = match.group()
        if token == "`":
            template = not template
        elif template:
            if token != "${":
                continue
            braces.append(True)
            template = False
            token = "{"
        elif token == "{":
            braces.append(False)
        elif token == "}" and braces:
            template = braces.pop()
        yield token, match.start()


def expression_tokens(source: str) -> Iterator[tuple[str, int]]:
    # Keep the callee but omit type lists in f<K, V>(...) and T<K, V>.member.
    # Replay ordinary comparisons as soon as the sequence cannot be a type list.
    pending = []
    depth = 0
    previous = ""
    for token, offset in tokens(source):
        if pending and not depth and token in ("(", "."):
            pending.clear()
        if token == "<" and previous.isidentifier():
            depth += 1
        elif depth and token == ">":
            depth -= 1
        elif pending and (not depth or not (token.isidentifier() or token in (",", ".", "?", "[", "]"))):
            yield from pending
            pending.clear()
            depth = 0
        if depth or pending:
            pending.append((token, offset))
        else:
            yield token, offset
        previous = token
    yield from pending


@dataclass
class Expression:
    operators: list[int] = field(default_factory=list)
    questions: list[int] = field(default_factory=list)


@dataclass(frozen=True)
class Finding:
    line: int
    column: int
    count: int


def check(source: str) -> list[Finding]:
    """Count each chain in source order, without recursing down its operands."""
    overlong = []
    stack = []
    current = Expression()
    previous = ""
    for token, offset in expression_tokens(source):
        if token in ("(", "[", "{"):
            # Grouping shares the outer chain. Calls, indices, blocks and
            # interpolation have independent expressions, even inside a chain.
            call = previous.isidentifier() and previous not in ("return", "throw", "yield", "in", "await")
            group = token == "(" and not call and previous not in (")", "]", "?.")
            stack.append(current)
            current = Expression(current.operators) if group else Expression()
        elif token in (")", "]", "}", ",", ";", "=>"):
            parent = stack.pop() if token in (")", "]", "}") and stack else Expression()
            if current.operators is not parent.operators and len(current.operators) > LIMIT:
                overlong.append(current.operators)
            current = parent
        elif token in ("||", "&&"):
            current.operators.append(offset)
        elif token == "?":
            current.questions.append(offset)
        elif token == ":" and current.questions:
            current.operators.append(current.questions.pop())
        previous = token

    if len(current.operators) > LIMIT:
        overlong.append(current.operators)
    if not overlong:
        return []
    starts = [0] + [m.end() for m in re.finditer("\n", source)]
    findings = []
    for operators in overlong:
        # A nested consequent may close before its enclosing ternary.
        offset = sorted(operators)[LIMIT]
        line = bisect_right(starts, offset)
        findings.append(Finding(line, offset - starts[line - 1] + 1, len(operators)))
    return sorted(findings, key=lambda f: (f.line, f.column))


def source_files(path: Path) -> Iterator[Path]:
    if path.is_file() and path.suffix == ".zr":
        yield path
        return
    if not path.is_dir():
        raise ValueError(f"{path}: expected a .zr file or directory")

    def fail(error: OSError) -> None:
        raise error

    found = False
    for root, dirs, files in os.walk(path, onerror=fail):
        if ".git" in dirs:
            dirs.remove(".git")
        for name in files:
            if name.endswith(".zr"):
                found = True
                yield Path(root) / name
    if not found:
        raise ValueError(f"{path}: no .zr files found")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", nargs="+", type=Path, help=".zr files or directories (recursive)")
    args = parser.parse_args()
    total = 0
    try:
        files = sorted({file for path in args.paths for file in source_files(path)})
        for path in files:
            try:
                source = path.read_text(encoding="utf-8-sig")
            except UnicodeDecodeError as error:
                raise ValueError(f"{path}: {error}") from error
            for issue in check(source):
                print(f"{path}:{issue.line}:{issue.column}: t962u: conditional chain has "
                      f"{issue.count} operators (||, &&, ?:); maximum {LIMIT}. "
                      "Split into short checks preserving short-circuit order.")
                total += 1
    except (OSError, ValueError) as error:
        print(f"{parser.prog}: {error}", file=sys.stderr)
        return 2
    print(f"Checked {len(files)} .zr file(s); {total} overlong chain(s).")
    return int(total != 0)


if __name__ == "__main__":
    sys.exit(main())
