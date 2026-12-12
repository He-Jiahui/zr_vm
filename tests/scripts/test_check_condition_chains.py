#!/usr/bin/env python3
"""Regression cases for the opt-in t962u source checker."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPTS = Path(__file__).resolve().parents[2] / "scripts"
sys.path.insert(0, str(SCRIPTS))
from check_condition_chains import Finding, check  # noqa: E402


def chain(n, op="||"):
    return f" {op} ".join(f"x{i}" for i in range(n + 1))


class ChainTests(unittest.TestCase):
    def test_inclusive_limit_counts_operators_not_operands(self):
        for op in ("||", "&&"):
            with self.subTest(op=op):
                self.assertEqual(check(chain(16, op)), [])
                self.assertEqual(check(chain(17, op)), [Finding(1, len(chain(16, op)) + 2, 17)])

    def test_both_ternary_associations_point_to_17th_question(self):
        for prefix, suffix in (("a ? b : ", ""), ("a ? ", " : b")):
            with self.subTest(prefix=prefix):
                self.assertEqual(check(prefix * 16 + "c" + suffix * 16), [])
                text = prefix * 19 + "c" + suffix * 19
                self.assertEqual(check(text), [Finding(1, len(prefix) * 16 + 3, 19)])

    def test_mixed_grouped_chain_includes_both_arms_across_lines(self):
        start = f"return ({chain(5)}) ? ({chain(5, '&&')}) :\n    ({chain(5)})"
        self.assertEqual(check(start + ";"), [])
        self.assertEqual(check(start + "\n  && ready;"), [Finding(3, 3, 17)])

    def test_separate_expressions_and_nested_calls(self):
        ok = chain(16)
        self.assertEqual(check(f"if ({ok}) {{ return {ok}; }}\nif ({ok}) {{ return false; }}"), [])
        self.assertEqual(check(f"let a = [{ok}, {ok}];\nreturn f({ok}, g({ok})) && a[{ok}];"), [])
        text = f"{ok}\n|| f({chain(17)},\n{chain(18)}) && done;"
        self.assertEqual([f.count for f in check(text)], [18, 17, 18])

    def test_generic_call_and_comparison_grouping(self):
        ok = chain(16)
        self.assertEqual(check(f"return f<A, Box<B>>({ok}) || done;"), [])
        for term in ("f<A, B>(x)", "x < y", "x > (y)", "a?.test()"):
            with self.subTest(term=term):
                self.assertEqual(check(f"{chain(8)} && {term} && {chain(7)};")[0].count, 17)

    def test_trivia_literals_and_non_conditional_punctuation(self):
        noise = chain(25)
        text = (
            f'// {noise}\n/* {noise}\n */ let s = "escaped \\" {noise}";\n'
            f"let t = `escaped \\` {noise}`;\n"
            f"let x: bool? = item?.value == '?' | flag & mask && {chain(15)};"
        )
        self.assertEqual(check(text), [])
        self.assertEqual(check(f"{chain(16)} /* ; ) */ // ;\n && x;"), [Finding(2, 2, 17)])

    def test_template_interpolations_are_separate_code(self):
        text = "`" + chain(18) + "${" + chain(16) + '} ${f("}") && ' + chain(16) + "}`"
        self.assertEqual(check(text), [Finding(1, text.rindex("||") + 1, 17)])

    def test_generated_comparisons_and_deep_nesting_are_iterative(self):
        comparisons = " ||\n    ".join(f"n != fields[{i}].length" for i in range(326))
        self.assertEqual(check(f"if ({comparisons}) {{ return 1; }}")[0].count, 325)
        self.assertEqual(check(chain(538))[0].count, 538)
        self.assertEqual(check("(x && " * 2500 + "y" + ")" * 2500), [Finding(1, 100, 2500)])


class CommandTests(unittest.TestCase):
    def run_checker(self, *paths):
        return subprocess.run([sys.executable, SCRIPTS / "check_condition_chains.py", *paths],
                              capture_output=True, text=True)

    def test_recursive_read_only_scan_and_exit_codes(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "src").mkdir()
            good = root / "ok.zr"
            good.write_text(chain(16), encoding="utf-8")
            (root / "skip.txt").write_text(chain(17), encoding="utf-8")
            self.assertEqual(self.run_checker(root).returncode, 0)
            bad = root / "src" / "generated.zr"
            data = (chain(16) + "\r\n  || x;").encode("utf-8-sig")
            bad.write_bytes(data)
            result = self.run_checker(root, bad)
            self.assertEqual(result.returncode, 1)
            self.assertIn(f"{bad}:2:3: t962u: conditional chain has 17", result.stdout)
            self.assertIn("maximum 16", result.stdout)
            self.assertIn("Checked 2 .zr file(s); 1 overlong", result.stdout)
            self.assertEqual(bad.read_bytes(), data)

    def test_bad_input_is_not_a_clean_scan(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self.assertEqual(self.run_checker(root).returncode, 2)
            path = root / "missing.zr"
            self.assertEqual(self.run_checker(path).returncode, 2)
            path.write_bytes(b"\xff")
            result = self.run_checker(path)
            self.assertEqual(result.returncode, 2)
            self.assertIn(str(path), result.stderr)


if __name__ == "__main__":
    unittest.main()
