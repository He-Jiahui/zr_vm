---
related_code:
  - zr_vm_language_server/src/zr_vm_language_server/module/lsp_host_catalog.c
  - zr_vm_language_server/src/zr_vm_language_server/module/lsp_host_catalog_parse.c
  - zr_vm_language_server/src/zr_vm_language_server/project/lsp_workspace.c
  - zr_vm_language_server_extension/src/extension.ts
  - zr_vm_language_server/stdio/stdio_workspace_files.c
  - zr_vm_language_server/stdio/stdio_navigation.c
  - zr_vm_language_server/stdio/stdio_request_dispatch.c
  - zr_vm_language_server/stdio/zr_vm_language_server_stdio_internal.h
implementation_files:
  - zr_vm_language_server/stdio/stdio_workspace_files.c
plan_sources:
  - docs/plans/lsp/optimize/00-baseline-and-contract.md
  - docs/plans/lsp/optimize/02-snapshots-workspaces-and-diagnostics.md
tests:
  - tests/lsp_host_catalog_stdio.py
  - tests/lsp_host_members_stdio.py
  - tests/lsp_component_outline_stdio.py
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
import and for `import("zircon.math")`. Modules may have any name except
`zr` and `zr.*`; [Native Interface Descriptions](native-interface-description.md)
covers the format and the member types. A changed catalog analyzes the loaded
sources of its project again.

In `class Player:zircon.Component`, hover and definition on `Component` use
the class published by the current project's `zircon` import. The same rule
applies to an import alias. References from the read-only class declaration
include those base names, not unrelated qualified names with the same spelling.
Published types in annotations, return types and generic arguments work the
same way. A base must be a published class or interface.
Catalog replacement updates this navigation without reopening the component.
This lookup does not install a runtime class or authorize rename.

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

`textDocument/hover` works directly on a published declaration URI without
opening it as source. Hovering a function name shows its signature and available
documentation. Module and type names use the same metadata as source hover.
The range covers only the declared name, excluding the following delimiter.
An outdated or incomplete URI yields no hover, even if another project still
publishes the same member. Virtual documents remain read-only.

`workspace/symbol` searches the current publications of loaded projects by
module, function and type name. As with source symbols, a query is an ASCII
case-insensitive substring of the name. The results retain the owning project:
identical members from different projects point to separate declaration URIs.
A category such as `zircon.math` has one module hit, not a second hit for its
`math` link in the root module.

`textDocument/documentSymbol` on that URI lists the published declarations.
Hierarchical clients see the module with its children, full declaration ranges
and name selections. Flat clients get name locations and module containers.
An outdated publication supplies no outline. Parameters are not exports.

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

## Component source outlines

The native stdio server selects the `textDocument/documentSymbol` response
from `capabilities.textDocument.documentSymbol.hierarchicalDocumentSymbolSupport`.
When true, a class such as `FirstComponent:zircon.Component` has its own
`children`, including `update`. Two components in one file can both declare
`update`: each occurrence belongs to its declaring scope. `range` covers the
method and `selectionRange` selects its name, in the negotiated position
encoding. Locals and calls inside the body do not become outline entries.

Without that capability, clients receive flat `SymbolInformation` entries
with the declaring type in `containerName` for its members. Both forms use
the current document analysis, including unsaved edits. The open buffer at
the resolved project entry URI can supply the entry before its first save.
Closing the buffer restores the disk version or clears the outline if there
is no file. These source navigation results grant no rename rights.
