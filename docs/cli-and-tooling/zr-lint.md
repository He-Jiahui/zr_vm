# Lint and format Zr

Run `zr lint` from the project directory to check `.zr` files without changing them.
Use `--fix` to apply the safe edits. Neither command runs the program.

```sh
zr lint src/main.zr
zr lint --check src
zr lint --fix src
zr lint --config team.zrlint --fix src/main.zr
```

The optional path defaults to `.`. Directory checks recurse, skipping links,
hidden directories, `bin`, `build` and `node_modules`. Each changed file is
replaced atomically; a directory run is not a transaction. Findings go to
stderr as `path:line:column: warning[zrlint.rule]: message` with one-based
lines and UTF-8 byte columns. Exit status is `0` for clean or successfully fixed
input, `1` for remaining issues, invalid configuration or I/O errors, and `2`
for invalid arguments. `--check` is the default and conflicts with `--fix`.

Use `zr check` for compiler checks. `zr lint project.zrp` and `zr --lint project.zrp`
retain the separate read-only [StrictNoGC](strict-no-gc.md) project check.

## Configuration

Add a file named `.zrlint` beside the source or in a parent directory. The
nearest file wins, without merging. `--config` selects one file ending in
`.zrlint` for the entire CLI invocation, relative to the working directory.
The CLI uses the defaults below if it finds no config. An empty JSON object
`{}` enables these same defaults in the editor.

```json
{
  "tabSize": 4,
  "insertSpaces": true,
  "trimTrailingWhitespace": true,
  "insertFinalNewline": true,
  "spaceAfterComma": true,
  "spaceAroundAssignment": true,
  "maxLineLength": 0
}
```

Every setting is optional. Use a UTF-8 JSON object up to 64 KiB, with no comments,
trailing commas, duplicate keys or unknown settings. An invalid config prevents
formatting of the affected file. See the [JSON schema](../../zr_vm_language_server_extension/schemas/zrlint.schema.json).

- `tabSize` is an integer from 1 to 32. Set `insertSpaces` to `false` for one tab per block level.
- `trimTrailingWhitespace` removes trailing spaces and tabs. `insertFinalNewline` adds a missing newline to nonempty output, using the first line ending or LF. Turning either off preserves the corresponding whitespace.
- `spaceAfterComma` and `spaceAroundAssignment` add missing spaces between same-line items and around standalone `=`. They do not collapse existing alignment or split compound operators. Formatting preserves literal text and does not reflow code.
- `maxLineLength` counts Unicode code points, including tabs as one each, excluding LF or CRLF. Set it to 1 through 10000 to report long lines, or 0 to disable. Long lines are not automatically wrapped and can still fail `--fix`.

## VS Code

The desktop and web extensions open `.zrlint` and named `*.zrlint` files as
JSON with completion and validation. Save `.zrlint` to refresh diagnostics
for open Zr sources. Web discovery stops at the workspace folder. The language
server checks the current editor buffer, including unsaved edits, and reports
up to 500 lint findings per document alongside compiler diagnostics.

Use **Quick Fix**, **Zr: Fix All Lint Issues**, **Format Document** or **Format
Selection**. Fix All formats the entire document, not just the visible findings.
For automatic fixes on explicit saves, add this to VS Code settings:

```json
{
  "[zr]": {
    "editor.codeActionsOnSave": { "source.fixAll.zr": "explicit" }
  }
}
```

Without `.zrlint`, editor style diagnostics and Fix All stay off. Formatting
continues to use editor indentation preferences, and `zr fmt file.zr` keeps
its existing four-space behavior. With `.zrlint`, both use the same settings as
`zr lint --fix`.
