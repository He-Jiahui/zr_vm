#ifndef ZR_VM_PARSER_COMPILER_UNION_IMPORT_H
#define ZR_VM_PARSER_COMPILER_UNION_IMPORT_H

#include "zr_vm_parser/compiler.h"

/* The declaration of a union as source text, for modules that import it. Null for a union that another module cannot
 * use, such as one with a `const N: int` parameter. */
SZrString *compiler_union_build_import_text(SZrCompilerState *cs, const SZrUnionDeclaration *declaration);

/* The metadata field of the first variant that holds this text. */
#define ZR_PARSER_UNION_IMPORT_TEXT_FIELD "declaration"

/* Keep the declaration of an imported union for as long as the compiler state lives. */
TZrBool compiler_union_register_imported_declaration(SZrCompilerState *cs, const SZrTypePrototypeInfo *prototype);
void compiler_union_free_imported_declarations(SZrCompilerState *cs);

/* typeName is the name under which the union is registered. */
SZrAstNode *compiler_union_find_registered_import(SZrCompilerState *cs, SZrString *typeName);
/* Also finds aliases and names such as lib.U. */
SZrAstNode *compiler_union_find_imported_declaration(SZrCompilerState *cs, SZrString *typeName);

/* The union that an expression such as U.A(1) or lib.U.A(1) starts with. typeName is the type at the start of the
 * expression and becomes the name of an imported union. members lists what follows the union. */
SZrAstNode *compiler_union_find_expression_target(SZrCompilerState *cs, const SZrPrimaryExpression *primary,
                                                  SZrString **typeName, SZrAstNodeArray *members);

/* The type arguments of "Opt.Some(1)" come from the target or from the payloads. Both functions are only for unions with
 * type parameters whose name is written without arguments. */
TZrBool compiler_union_expression_fits(SZrCompilerState *cs, const SZrAstNode *node, SZrString *targetTypeName);
/* Null when the payloads do not determine every argument, as for "Opt.None". */
SZrString *compiler_union_expression_type_name(SZrCompilerState *cs, const SZrAstNode *node);

#endif
