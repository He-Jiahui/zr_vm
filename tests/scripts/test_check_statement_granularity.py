#!/usr/bin/env python3
"""Statement review is advisory, including for generated source."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPTS = Path(__file__).resolve().parents[2] / "scripts"
sys.path.insert(0, str(SCRIPTS))
from check_statement_granularity import Statement, statements  # noqa: E402


class StatementTests(unittest.TestCase):
    def test_layout_comments_and_literal_contents_do_not_pad_a_statement(self):
        source = '  return f(\n    "}; // not code", /* ;\n */ x\n); // ignored'
        self.assertEqual(list(statements(source)), [Statement(1, 3, 4, "simple", 7, False)])
        self.assertEqual(next(statements('return f("x", x);')).units, 7)

    def test_object_and_template_are_part_of_the_enclosing_statement(self):
        source = 'let {a} = get({ nested: { value: 2 } });\nreturn `; ${f("}")} ;`;'
        first, second = statements(source)
        self.assertEqual((first.line, first.end_line, first.units), (1, 1, 17))
        self.assertEqual((second.line, second.end_line, second.units), (2, 2, 9))
        self.assertFalse(second.packed)

    def test_headers_do_not_swallow_bodies_or_split_at_for_separators(self):
        source = ("fn run(): void {\n"
                  "  for (var i = 0; i < 3; i += 1) {\n"
                  "    if (ok(i)) { a(); } else if (retry(i)) {\n"
                  "      b();\n    }\n  }\n}")
        spans = list(statements(source))
        self.assertEqual([(s.kind, s.line) for s in spans],
                         [("for", 2), ("if", 3), ("simple", 3), ("if", 3), ("simple", 4)])
        self.assertTrue(all(not s.packed for s in spans))
        self.assertEqual(spans[2].units, 3)

    def test_count_only_additional_simple_statements_on_a_shared_line(self):
        spans = statements("a(\n  1); /* gap */ b(); c();\nd();")
        self.assertEqual([(s.line, s.end_line, s.packed) for s in spans],
                         [(1, 2, False), (2, 2, True), (2, 2, True), (3, 3, False)])

    def run_checker(self, *args, source=""):
        return subprocess.run([sys.executable, "-B", SCRIPTS / "check_statement_granularity.py", *args],
                              text=True, input=source, capture_output=True)

    def test_default_cutoff_and_generated_output_under_a_scanned_root(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "generated.zr"
            expression = " + ".join(["x"] * 50)
            path.write_text(f"return {expression};\nreturn -{expression};", encoding="utf-8")
            result = self.run_checker(directory, "--generated", path)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn(f"{path}:2:1: generated simple through line 2: 101 units", result.stdout)
            self.assertIn("1 source(s) (1 marked generated): 1 long, 0 packed", result.stdout)

    def test_advisory_cutoff_generated_stream_and_packing(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "main.zr"
            path.write_text("return a + b; x();", encoding="utf-8")
            args = (directory, "--generated", "-", "--max-units", "4")
            result = self.run_checker(*args, source="return a +\n  b + c;")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("<stdin>:1:1: generated simple through line 2: 6 units", result.stdout)
            self.assertIn("1 long, 1 packed", result.stdout)
            self.assertNotIn(str(path), result.stdout)
            result = self.run_checker(*args, "--show-packed", source="return a;")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn(f"{path}:1:15:", result.stdout)
            self.assertIn("0 long, 1 packed", result.stdout)

    def test_bad_input_is_not_a_completed_review(self):
        self.assertEqual(self.run_checker().returncode, 2)
        self.assertEqual(self.run_checker("--generated", "-").returncode, 2)
        self.assertEqual(self.run_checker("--max-units", "0", "--generated", "-", source="a();").returncode, 2)


if __name__ == "__main__":
    unittest.main()
