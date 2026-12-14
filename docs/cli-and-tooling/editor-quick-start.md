# Run or debug a ZR file in VS Code

Install `zr`, add its directory to `PATH`, and open a local `.zr` file. Choose **ZR: Run Current File** or **ZR: Debug Current File** from the command palette or editor title menu. Each command saves a modified buffer before launching. A canceled save cancels the launch. Run uses a VS Code process task, so filenames containing spaces remain one argument. Debug uses the file's directory for source mapping and does not need a `.zrp`.

An explicit `zr.executablePath` (or the legacy debug setting) takes precedence. Otherwise desktop searches absolute PATH entries for `zr` first and `zr_vm_cli` second, then checks bundled/development assets. `zr fmt <file>` and `zr check <file>` are available from the same CLI. A browser extension host cannot run native processes; it uses the packaged WebAssembly language server for editor features.

Add a [`.zrlint` file](zr-lint.md) containing `{}` to enable style diagnostics, quick fixes and **Zr: Fix All Lint Issues**. The editor and `zr lint --fix` share formatting settings.

The documented PowerShell VSIX packager uses the lockfile, packages to a versioned filename, then opens that exact archive and verifies the JS glue and WASM binary. Building a VSIX does not publish it to an extension registry.
