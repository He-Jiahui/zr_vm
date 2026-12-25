---
related_code:
  - zr_vm_library/include/zr_vm_library/native_interface.h
  - zr_vm_library/include/zr_vm_library/native_registry.h
  - zr_vm_lib_network/include/zr_vm_lib_network/interface_publisher.h
  - zr_vm_rust_binding/src/zr_vm_rust_binding/interface.c
  - zr_vm_language_server/src/zr_vm_language_server/module/lsp_host_catalog.c
  - zr_vm_language_server/src/zr_vm_language_server/module/lsp_host_catalog_parse.c
implementation_files:
  - zr_vm_library/src/zr_vm_library/native_binding/native_interface.c
  - zr_vm_lib_network/src/zr_vm_lib_network/network/interface_publisher.c
plan_sources:
  - user: 2026-12-25 publish host native interfaces to the language server
tests:
  - tests/library/test_native_interface.c
  - tests/library/test_interface_publisher.c
  - tests/lsp_host_members_stdio.py
  - zr_vm_rust_binding/rust/zr_vm_rust_binding/tests/interface_publisher.rs
doc_type: module-detail
---

# Native Interface Descriptions

A host registers native modules with `ZrLibModuleDescriptor`. Tools outside the
host process cannot read those descriptors. `zr_vm_library/native_interface.h`
writes them as JSON that a tool can read without loading the host.

```c
TZrChar *text = ZrLibrary_NativeInterface_SerializeRegistry(state->global);
if (text != ZR_NULL) {
    ZrLibrary_NativeInterface_WriteFile("project/.zircon/zr-language/interfaces.json", text);
    ZrLibrary_NativeInterface_FreeText(text);
}
```

`SerializeRegistry` describes every registered module except the official
`zr.*` ones, which each tool already has. `SerializeModules` takes a list of
descriptors and needs no VM. Both return `NULL` instead of a partial result.
`WriteFile` replaces the file in one step.

The text holds names, types and documentation. It holds no callbacks, addresses
or host file paths, and it does not let a tool call the host.

## Publication over loopback

A running host can also serve the description, so a tool sees modules that
appear or disappear while the host runs.

```c
ZrNetworkInterfacePublisher *publisher;
ZrNetwork_InterfacePublisher_Start("project/" ZR_NETWORK_INTERFACE_DIRECTORY, text, &publisher, error, sizeof(error));
/* After the host registers or removes a module: */
ZrNetwork_InterfacePublisher_Update(publisher, newText);
ZrNetwork_InterfacePublisher_Stop(publisher);
```

`Start` writes two files in the given directory:

| File | Content |
| --- | --- |
| `endpoint` | `127.0.0.1:<port>`; removed by `Stop` |
| `interfaces.json` | the description; kept after `Stop` for offline use |

A client connects, sends `manifest` and a newline, and reads the description
until the publisher closes the connection. Any other request gets no answer. A
slow client is dropped after a short time.

The publisher owns a thread and a copy of the text. It never enters a VM, so it
answers while a script runs. Call the serializer on the VM thread, then pass the
text to `Update` from any thread. An unchanged `interfaces.json` is not
rewritten. If a second publisher takes over the directory, the first one stops
writing there and leaves the newer `endpoint` file in place.

Only processes on the same machine can connect, but any of them can. The
description holds no secrets and the service accepts no commands, so it uses no
token.

### Relation to zrdbg/1

The debug agent keeps its own port and protocol. It serves one client, runs
only during a debug session, and is driven by the thread that runs the script. The interface service must answer several tools without a session,
so it is separate. Both use the loopback transport in `zr_vm_lib_network`, and
a host may run them at the same time.

### Rust hosts

`zr_vm_rust_binding` exposes both steps as `describe_native_modules` and
`InterfacePublisher`. Describing a `NativeModule` needs no runtime.

## What the language server does with it

The server reads `.zircon/zr-language/endpoint` in the project directory, then
`interfaces.json` if the endpoint does not answer. If neither exists there, it
looks in the closest parent directory that holds a `zircon-project.toml`.

A project can then import every published module by its own name, and the
compiler's type analysis uses the published types:

```zr
let graph = import("studio.scene.graph");
let height = graph.cameras().first().position.y; // float
```

Fields, methods, return types, base types, interfaces, enum members, constants
and generic arguments all take part. Completion, hover, signature help,
definition and references work on them, also after a call and while a chain is
still being typed. An unknown member is reported as an error. When the
description changes, the open files of that project are analyzed again.

- Type names are looked up in the module that uses them, then in the modules it
  links. Write `module.Type` to name a type of a module that is not linked.
- Descriptions belong to one project. Two projects can describe the same module
  name differently.
- Modules named `zr` or `zr.*` are ignored, because the server has its own.
- A description gives types only. The server cannot call the host, and running
  the script still needs the host's registered modules.

## Schema version 1

```text
{ schema_version: 1, modules: [ { owning_plugin, module } ] }
```

| Object | Required | Optional |
| --- | --- | --- |
| module | `name`, `version`, `functions`, `types` | `documentation`, `constants`, `module_links` |
| function | `name`, `parameters`, `return_type` | `min_argument_count`, `max_argument_count`, `generic_parameters`, `documentation` |
| parameter | `name`, `type_ref` | `passing_mode` (`in`, `out`, `ref`), `documentation` |
| type | `name`, `prototype_kind`, `fields` | `extends`, `implements`, `methods`, `meta_methods`, `enum_members`, `enum_value_type`, `generic_parameters`, `constructor_signature`, `allow_value_construction`, `allow_boxed_construction`, `documentation` |
| field | `name`, `type_ref` | `is_readonly`, `is_runtime_only`, `documentation` |
| method | as function | `is_static`, `is_readonly_receiver`, `property_name`, `property_reference_access`, `property_exports_writable_ref` |
| meta method | as function; `name` is the VM meta name, such as `CONSTRUCTOR` | `is_readonly_receiver` |
| enum member | `name`, `value_kind` | `value`, `documentation` |
| constant | `name`, `value_kind`, `type_ref` | `value`, `documentation` |
| generic parameter | `name` | `constraints`, `documentation` |
| module link | `name`, `module_name` | `documentation` |

`type_ref` and `return_type` are objects with a `type_name`. The name `any`
means that the host declared no type. `prototype_kind` is `module`, `class`,
`interface`, `struct`, `enum`, `union` or `native`.

- Boolean fields are written only when true, except the two construction flags.
- A callable with an empty `parameters` list and a nonzero
  `max_argument_count` takes arguments that the host did not describe.
- Integer values are decimal strings, because a JSON number loses digits beyond
  2^53. Floats are numbers, or the strings `nan`, `inf` and `-inf`.

The optional fields extend the version 1 files that existing hosts write. A
reader ignores fields it does not know, so old files and old readers still work.
A description larger than 8 MiB is refused.
