#ifndef ZR_COMPILER_SCRIPT_ENTRY_H
#define ZR_COMPILER_SCRIPT_ENTRY_H
#include "zr_vm_parser/parser.h"
TZrBool compiler_script_entry_prepare(SZrState *state, SZrAstNode *script, SZrString *sourceName, SZrString *moduleKey);
#endif
