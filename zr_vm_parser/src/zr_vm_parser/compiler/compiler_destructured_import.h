#ifndef ZR_VM_PARSER_COMPILER_DESTRUCTURED_IMPORT_H
#define ZR_VM_PARSER_COMPILER_DESTRUCTURED_IMPORT_H

#include "zr_vm_parser/compiler.h"

/* `let { f } = import("lib")`: whether the name of the module is a function that can be called as a member of it. */
TZrBool compiler_module_exports_function(SZrCompilerState *cs, SZrString *moduleName, SZrString *name);

/* Declares the functions in the pattern of a destructured import. Each becomes a variable with the type of the function.
 * The other names are left to the caller. */
TZrBool compiler_declare_destructured_functions(SZrCompilerState *cs, SZrAstNode *declaration);

/* A call of such a function means the same as `lib.f(...)`. Returns that call, or the node itself if it is something
 * else. The compiler state owns the result. */
SZrAstNode *compiler_destructured_function_call(SZrCompilerState *cs, SZrAstNode *node);

/* The variable that such a call reads the module from, or null. A closure that calls the function captures it too. */
SZrString *compiler_destructured_function_module(SZrCompilerState *cs, SZrString *name, SZrSyntaxContext syntaxContext);

/* Whether the name is such a variable. */
TZrBool compiler_is_destructured_module_variable(SZrCompilerState *cs, SZrString *name);

void compiler_init_destructured_imports(SZrCompilerState *cs);
void compiler_free_destructured_imports(SZrCompilerState *cs);

#endif
