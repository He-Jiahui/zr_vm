---
related_code:
  - zr_vm_parser/src/zr_vm_parser/compiler/compiler_type_order.c
  - zr_vm_parser/src/zr_vm_parser/compiler/declaration/compiler_announced_members.c
  - zr_vm_parser/src/zr_vm_parser/compiler/declaration/compiler_class.c
  - zr_vm_parser/src/zr_vm_parser/compiler/declaration/compiler_property.c
  - zr_vm_parser/src/zr_vm_parser/compiler/declaration/compiler_struct.c
  - zr_vm_parser/src/zr_vm_parser/compiler/compiler_bindings.c
  - zr_vm_parser/src/zr_vm_parser/compiler/expression/compile_expression_types.c
  - zr_vm_parser/src/zr_vm_parser/compiler/expression/compile_expression_support.c
  - zr_vm_parser/src/zr_vm_parser/compiler/expression/compile_expression_value_construct.c
  - zr_vm_parser/src/zr_vm_parser/type_inference/type_inference_generic_prototype.c
tests:
  - tests/parser/test_open_class_members.c
  - tests/parser/test_type_declaration_order.c
  - tests/benchmarks/probes/native/laterproperties.zr
  - tests/benchmarks/probes/native/mutualtypes.zr
  - tests/benchmarks/probes/native/openmembers.zr
doc_type: module-detail
---

# Members of an open class

A class or struct is open while its members are compiled: first the fields, then the methods and properties,
then the meta functions such as the constructor. A body can use every method, property and constructor of its own type,
in any order. That covers recursion, a member that comes later, and `new` or `init` of the type itself.

`compiler_type_announce_members` makes this work. After the fields and before the first body, it adds one entry for
each method and meta function with everything a call needs: name, parameters, result, access and modifiers, but no
function (`SZrTypeMemberInfo.isAnnounced`). A class that will get a constructor from the compiler has that announced
too. `compiler_type_publish_member` later puts the finished member in the same place, so member indexes do not change.

A property is announced by `compiler_property_bind`, which adds the property and its accessors with their symbols and
contract. Only the accessors have a body, and `compiler_property_compile_accessors` adds it to them later.

## Types that use each other

A class or struct is compiled in two steps, `compile_class_signature` and `compile_class_bodies` (and the same for
structs). Between them it is in `typePrototypes` with its fields and announced members (`ZR_TYPE_BUILD_DECLARED`).
`compiler_type_order.c` finds the types that use each other. All their signatures are compiled before the first body,
each after its base types and the structs that it stores. The bodies follow in the same order, so the methods of a base
class have their places in the method table before a derived class is finished.

While the bodies of a type are compiled, the type itself is `currentTypePrototypeInfo`, and an entry without a name
keeps its place in `typePrototypes` (`ZR_TYPE_BUILD_OPEN`). The layout id of a struct is its position among the types
that the runtime gets. It must not change when a body adds another type, such as `Pair<int>`.

## Calls

An announced member has no function yet, and its site must not hold one: functions are written to a module inside the
functions that refer to them, so two methods that call each other would never end. The site finds the member by
name when it runs. `emit_load_announced_member` loads it from the type for a constructor or a struct method; other
methods are looked up on the receiver, which also selects an override. A member that is already complete keeps its
direct call. In a hot path it is therefore still faster to declare the callee first.

A getter or setter that is announced is called in the same way, under its hidden accessor name.

The compiler checks the arguments of both kinds alike. The result of a later method without a declared return type
is `object` if its body returns a value.

## Generic classes

An instance such as `Box<int>` copies the members of `Box<T>`. If the instance is first used inside `Box<T>`, that
copy lacks what comes later. `type_inference_refresh_generic_instances` builds such instances again before each member
and once more when the class is complete.

## Limits

- An object made with `new Box<T>` while `T` is still open does not know its type argument at run time. Its fields can
  be read, but a method call on it through `Box<int>` fails with `layout-mismatch`.
