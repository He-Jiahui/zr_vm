---
related_code:
  - zr_vm_language_server/src/zr_vm_language_server/module/lsp_host_catalog.c
  - zr_vm_language_server/src/zr_vm_language_server/project/lsp_workspace.c
  - zr_vm_language_server_extension/src/extension.ts
  - zr_vm_language_server/stdio/stdio_workspace_files.c
  - zr_vm_language_server/stdio/stdio_request_dispatch.c
  - zr_vm_language_server/stdio/zr_vm_language_server_stdio_internal.h
implementation_files:
  - zr_vm_language_server/stdio/stdio_workspace_files.c
plan_sources:
  - docs/plans/lsp/optimize/00-baseline-and-contract.md
  - docs/plans/lsp/optimize/02-snapshots-workspaces-and-diagnostics.md
tests:
  - tests/lsp_host_catalog_stdio.py
  - tests/language_server/stdio_file_operation_capabilities_smoke.js
  - tests/language_server/stdio_smoke.js
doc_type: module-detail
---

# Workspace File Operation Contract

The native stdio server advertises only file-operation requests and
notifications that have an observable implementation. `didCreate`, `didDelete`
and `didRename` use the workspace index; `willRename` returns a versioned
`WorkspaceEdit` after validating the cached disk/open-document snapshots.
`willCreateFiles` and `willDeleteFiles` are intentionally absent because their
implementation returned only `null`; requests receive the exact JSON-RPC
`-32601 Method not found` envelope.

`willRename` borrows URI and source data from the current semantic/workspace
context while it constructs JSON synchronously. It copies edit ranges and
captures the open document version (`null` for an unopened disk snapshot).
Clients must honor open-document versions to reject stale edits. A `null`
version does not guard against disk changes after response construction. A changed
unopened source file invalidates the plan and returns `null`; it is not silently
re-read to manufacture an edit. The operation is limited to files accepted by
the active workspace roots and supported ZR/module extensions.

The smoke fixture covers the four registrations, exact negative envelopes,
unopened project indexing, open-overlay version changes, stale disk rejection,
same-URI rejection, rename indexing and definition navigation. Browser parity
for file operations remains a Plan 05 gate; this document records native
ownership only.

## Published host interfaces

The native extension watches `**/.zircon/zr-language/{interfaces.json,endpoint}`
with `workspace/didChangeWatchedFiles`. Other clients should send the same
create, change and delete notifications. Open the ZE project folder in the
workspace so publications above nested `.zrp` assemblies are in scope.

On a notification the server refreshes only the affected host catalogs. It
looks in the assembly directory first, then at the closest `zircon-project.toml`
boundary. The loopback service takes precedence over the saved manifest.
An empty publication or the loss of both sources removes the old suggestions.
Source documents and their unsaved versions stay open. Completion, hover and signature help
in class methods use the same descriptors for `zircon.math` via the root
import and for `import("zircon.math")`.

For a parsed call, `textDocument/signatureHelp` reads the published function
label, parameter types, return type and optional documentation. A local method
whose receiver shadows the import keeps its own signature. The comma between
two arguments selects the second parameter even in the gap before its token;
a comma in a comment does not.

For a published call inside `zircon.Component`, `textDocument/definition`
selects the function name in a read-only `zr-decompiled:` declaration. Both
`zircon.math` through the root import and a direct category import use the
same declaration. Clients request the text with `zr/nativeDeclarationDocument`
and the complete returned URI, including its query. This shows the registered
interface, not the Rust implementation. The URI includes the owning `.zrp`,
provider generation, and a `zr-host-catalog:/` fingerprint of the publication.
A changed or unavailable catalog cannot supply the old document; request the
definition again. An identical republication can reuse the URI. The server
rejects host navigation from a stale fallback AST. This does not grant
rename or executable binding authority.

From the published function name, `textDocument/references` searches the
owning project's `.zr` sources, including components outside the entry graph
and new unsaved buffers. An open buffer takes precedence over disk. Static
root and category imports must resolve to the same registered member; a
shadowing local or parameter does not count. Nested projects, fallback or
syntax-error trees and stale publications are excluded. `includeDeclaration`
adds the read-only virtual declaration once. This lookup does not authorize
`prepareRename` or `rename`.

This is a publication trigger, not polling: changes confined to the host's
in-memory registry require the host to republish. The catalog contains no
executable callbacks and does not register modules in the running VM.
