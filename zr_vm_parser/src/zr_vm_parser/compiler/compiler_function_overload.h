#ifndef ZR_VM_PARSER_COMPILER_FUNCTION_OVERLOAD_H
#define ZR_VM_PARSER_COMPILER_FUNCTION_OVERLOAD_H

#include "compiler_internal.h"

/* Functions with the same name in one scope are overloads. The first keeps its name for its variable, and the others
 * get names that no source text can contain. */
void compiler_number_function_overloads(SZrAstNodeArray *statements);

/* Reports a function whose parameters are the same as those of an earlier overload. */
void compiler_check_function_overload(SZrCompilerState *cs, const SZrAstNodeArray *statements, SZrAstNode *function);

/* The variable of overload `index` of a function. */
SZrString *compiler_function_overload_name(SZrState *state, SZrString *name, TZrUInt32 index);
SZrString *compiler_function_variable_name(SZrState *state, const SZrFunctionDeclaration *declaration);

/* The name in the source text of an overload from another module. */
SZrString *compiler_function_source_name(SZrState *state, SZrString *variableName);

/* The function that a direct call selects. Returns false when the callee is not one of several functions. */
TZrBool compiler_load_called_overload(SZrCompilerState *cs, const SZrPrimaryExpression *call);

#endif
