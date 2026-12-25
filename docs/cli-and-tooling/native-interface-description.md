---
related_code:
  - zr_vm_library/include/zr_vm_library/native_interface.h
  - zr_vm_library/include/zr_vm_library/native_registry.h
  - zr_vm_language_server/src/zr_vm_language_server/module/lsp_host_catalog.c
implementation_files:
  - zr_vm_library/src/zr_vm_library/native_binding/native_interface.c
plan_sources:
  - user: 2026-12-25 publish host native interfaces to the language server
tests:
  - tests/library/test_native_interface.c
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
