#ifndef ZR_VM_PARSER_COMPILER_GENERIC_IMPORT_H
#define ZR_VM_PARSER_COMPILER_GENERIC_IMPORT_H

#include "zr_vm_parser/compiler.h"

/* Another module can only build Box<int> when it knows the type parameters of Box. They travel in the metadata object
 * of the type. Gives the constant that holds this object, or hasMetadata = false when the type has none. */
TZrBool compiler_type_export_metadata(SZrCompilerState *cs, const SZrTypePrototypeInfo *info, TZrBool *hasMetadata,
                                      TZrUInt32 *constantIndex);

/* Reads the type parameters of an imported type from its metadata object. */
TZrBool compiler_generic_import_parameters(SZrCompilerState *cs, SZrTypePrototypeInfo *info);

/* Whether typeName is an instance, such as Box<int>, of a generic type that this module can build itself. */
TZrBool compiler_generic_import_builds_instance(SZrCompilerState *cs, SZrString *moduleName, SZrString *typeName);

#endif
