#ifndef ZR_VM_PARSER_COMPILER_ANNOUNCED_MEMBERS_H
#define ZR_VM_PARSER_COMPILER_ANNOUNCED_MEMBERS_H

#include "compiler/compiler_internal.h"

/* The bodies of a type are compiled one after another, but each may use any method or constructor of the type. Before
 * the first body, the type therefore gets the signatures of all its callable members. Such an announced member has no
 * function yet. Code that uses it finds it by name when it runs: a function constant would make the functions of a
 * recursive method contain each other, and they are stored inline in binary modules. */
TZrBool compiler_type_announce_members(SZrCompilerState *cs, SZrTypePrototypeInfo *info, SZrAstNodeArray *members);

/* The symbol of the announced member, so that its declaration is registered only once. */
TZrSymbolId compiler_type_announced_symbol(const SZrTypePrototypeInfo *info, const SZrAstNode *declaration);

/* Adds the type to the known types when all its members are complete. */
void compiler_type_complete(SZrCompilerState *cs, const SZrTypePrototypeInfo *info);

/* Adds a complete member. It takes the place of its announcement. */
void compiler_type_publish_member(SZrCompilerState *cs, SZrTypePrototypeInfo *info, const SZrTypeMemberInfo *member);

#endif
