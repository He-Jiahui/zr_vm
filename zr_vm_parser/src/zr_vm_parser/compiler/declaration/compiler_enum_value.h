#ifndef ZR_VM_PARSER_COMPILER_ENUM_VALUE_H
#define ZR_VM_PARSER_COMPILER_ENUM_VALUE_H

#include "zr_vm_parser/compiler.h"

/* Evaluates `= expression` of an enum member. The expression can use earlier members of the enum, whose values the object
 * holds. The result has the value type of the enum. Reports an error and returns false if there is none. */
TZrBool compiler_enum_evaluate_member(SZrCompilerState *cs, const SZrEnumDeclaration *enumDeclaration,
                                      SZrObject *earlierMembers, SZrString *valueTypeName, SZrAstNode *expression,
                                      SZrTypeValue *outValue);

/* Reports an error and returns false for a name that an earlier member has. */
TZrBool compiler_enum_check_member_name(SZrCompilerState *cs, SZrObject *earlierMembers, const SZrAstNode *member);

#endif
