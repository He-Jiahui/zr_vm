# Contributing

Use a checkout with the repository’s pinned submodules. Follow the build and validation notes in `docs/wiki/04-tools/build-validation.md`. Include a regression for observable behavior changes. Changes to a language rule must update `docs/zr_language_specification.md`; regenerate reference tables after changing their owning headers or lexer. Report security issues as described in `SECURITY.md`.

## Checking ZR condition chains (draft, t962u)

Run `python3 scripts/check_condition_chains.py examples demos` or pass one or
more `.zr` files or source directories. Directories include generated `.zr`
files recursively. Run the checker after generation, before compiling.

Keep each chain to **16 operators** in total. Count `||`, `&&` and each
`? :` pair once, including grouped operands and both ternary arms. For example,
`(a && b) || (c ? d : e)` counts as three. Line breaks do not reset the
count. Separate statements, call arguments, indices, collection elements and
template interpolations have their own counts. Split long checks into short
early returns preserving evaluation order, short-circuiting and failure codes.

The checker reports the 17th operator's 1-based line and character column and
the total for that chain. Exit codes: `0` clean, `1` findings, `2` input error
(including an empty source directory). Run its tests with
`python3 tests/scripts/test_check_condition_chains.py`.

This read-only source scan assumes valid UTF-8 ZR. It uses token and delimiter
heuristics, not type resolution or macro expansion. Ambiguous generic calls
and comparisons may need manual review. It does not change `zr lint`, language
acceptance, compiler stack safety or any build or test gate.
