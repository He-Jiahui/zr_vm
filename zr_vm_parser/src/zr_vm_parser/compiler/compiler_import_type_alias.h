#ifndef ZR_VM_PARSER_COMPILER_IMPORT_TYPE_ALIAS_H
#define ZR_VM_PARSER_COMPILER_IMPORT_TYPE_ALIAS_H

#include "zr_vm_parser/compiler.h"

/* The module of `let { ... } = import("module")`, or null for another node. */
SZrString *compiler_destructured_import_module(const SZrAstNode *node);

/* The name that an entry of the pattern declares, and the name it has in the module. */
TZrBool compiler_destructuring_entry(SZrAstNode *entry,
        const SZrIdentifier **outBinding, SZrString **outFieldName,
        SZrFileRange *outLocation);

/* Declares the types of a destructured import. The signatures of functions need them before the statement itself is
 * compiled, so it can be called earlier for the same node. */
TZrBool compiler_register_imported_destructured_type_aliases(
        SZrCompilerState *cs, SZrAstNode *node);

/* The name of the generic type that `name` stands for: `let { P: Pair } = import("lib")` declares `P` for `Pair`.
 * Returns `name` itself when it is not a declared name of an imported type. */
SZrString *compiler_imported_generic_name(
        SZrCompilerState *cs, SZrString *name, SZrSyntaxContext syntaxContext);

#endif
