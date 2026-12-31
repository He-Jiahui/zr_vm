#ifndef ZR_VM_PARSER_COMPILER_MODULE_VALUES_H
#define ZR_VM_PARSER_COMPILER_MODULE_VALUES_H

#include "zr_vm_parser/compiler.h"

/* A class method can capture the variables of its module. Constructors, properties, operators and the methods of structs
 * are called as plain functions and cannot. They read the functions and constants of the module from hidden static
 * members of their type instead, which the module fills in once both the type and the value exist. */

/* Whether the name is a function or constant of the module that the member being compiled can read that way. */
TZrBool compiler_is_module_value(SZrCompilerState *cs, SZrString *name, SZrSyntaxContext syntaxContext);

/* Loads the value into a new slot. Returns false when the name is not a variable of the module; reports an error for a
 * variable that cannot be read. */
TZrBool compiler_load_module_value(SZrCompilerState *cs, SZrString *name, SZrSyntaxContext syntaxContext,
                                   SZrFileRange location);

/* Stores the values that types have asked for and that exist by now. Call in the code of the module itself. */
void compiler_store_module_values(SZrCompilerState *cs);

void compiler_init_module_values(SZrCompilerState *cs);
void compiler_free_module_values(SZrCompilerState *cs);

#endif
