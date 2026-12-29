#ifndef ZR_VM_PARSER_COMPILER_PROPERTY_H
#define ZR_VM_PARSER_COMPILER_PROPERTY_H

#include "zr_vm_parser/compiler.h"

typedef enum EZrCompilerPropertyContainerKind {
    ZR_COMPILER_PROPERTY_CONTAINER_CLASS = 0,
    ZR_COMPILER_PROPERTY_CONTAINER_STRUCT,
    ZR_COMPILER_PROPERTY_CONTAINER_INTERFACE,
} EZrCompilerPropertyContainerKind;

/* Adds the property and its accessors to the type, without the bodies of the accessors. An accessor of an interface can
 * get an empty function that holds its signature. */
TZrBool compiler_property_bind(
        SZrCompilerState *cs,
        SZrTypePrototypeInfo *prototype,
        SZrAstNode *propertyNode,
        SZrString *ownerTypeName,
        EZrCompilerPropertyContainerKind containerKind,
        TZrUInt32 declarationOrder,
        TZrBool compilesSignatures);

/* Compiles the accessors of a property that is announced in a class or struct. */
TZrBool compiler_property_compile_accessors(SZrCompilerState *cs, SZrTypePrototypeInfo *prototype,
                                            SZrAstNode *propertyNode, SZrString *superTypeName);

#endif
