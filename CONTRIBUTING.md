# Contributing

Use a checkout with the repository’s pinned submodules. Follow the build and validation notes in `docs/wiki/04-tools/build-validation.md`. Include a regression for observable behavior changes. Changes to a language rule must update `docs/zr_language_specification.md`; regenerate reference tables after changing their owning headers or lexer. Report security issues as described in `SECURITY.md`.

## Checking ZR condition chains

This draft t962u check is **opt-in**, not a merge requirement. From the repo
root, use Python 3 (standard library only). No VM build is needed.

```sh
python3 scripts/check_condition_chains.py examples demos
python3 scripts/check_condition_chains.py examples/tour --generated tests/fixtures/projects/syntax_reference_v1/generated
```

The second command checks the tour alongside a checked-in generated-source
template. For your own project, run the generator first, then check its actual
output **before compiling**. For example, with handwritten files in `src` and
two output locations:

```sh
python3 scripts/check_condition_chains.py src --generated build/generated --generated out/contracts.zr
```

Each path can be a `.zr` file or a directory. Scans recurse into untracked and
Git-ignored output too. `--generated` is repeatable and can be used alone. It
labels findings and reports generated coverage separately from other inputs;
the same file under overlapping roots is counted once as generated. Ordinary
paths still check **all** `.zr` files below them, without guessing provenance
from names or comments. The checker never runs generators or checks freshness.

For a generator that emits one UTF-8 ZR source on stdout, use `--generated -`
once. This example emits 17 operands (16 operators); change `17` to `18` to
exercise a finding at `<stdin>`:

```sh
python3 -c "print('return ' + ' && '.join(['true'] * 17) + ';')" | python3 scripts/check_condition_chains.py examples/tour --generated -
```

Keep each chain to **16 operators** in total. Count `||`, `&&` and each
`? :` pair once, including grouped operands and both ternary arms. For example,
`(a && b) || (c ? d : e)` counts as three. Line breaks do not reset the
count. Separate statements, call arguments, indices, collection elements and
template interpolations have their own counts. Split long checks into short
early returns preserving evaluation order, short-circuiting and failure codes.
For generated findings, fix the generator and regenerate rather than editing
its output. Count operators within each emitted row **and** between rows
before appending the next row to a guard.

The checker reports the 17th operator's 1-based line and character column and
the total for that chain. Exit codes: `0` clean, `1` findings, `2` input error
(including a missing path, a directory with no `.zr` files or a blank explicit
generated input). Check the generator's own exit status separately. Run tests with
`python3 tests/scripts/test_check_condition_chains.py`.

This read-only source scan assumes valid UTF-8 ZR. It uses token and delimiter
heuristics, not type resolution or macro expansion. Ambiguous generic calls
and comparisons may need manual review. It does not change `zr lint`, language
acceptance, compiler stack safety or any build or test gate.
