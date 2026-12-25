/* 声明函数 thunk 表与模块导出描述符的发射接口。 */
#ifndef ZR_VM_PARSER_BACKEND_AOT_LLVM_MODULE_ARTIFACTS_H
#define ZR_VM_PARSER_BACKEND_AOT_LLVM_MODULE_ARTIFACTS_H

#include "backend_aot/backend_aot_llvm_module_prelude.h"

void backend_aot_llvm_write_function_thunk_table(FILE *file,
                                                 const SZrAotFunctionTable *functionTable,
                                                 TZrBool stripGeneratedSymbols);
void backend_aot_llvm_write_module_exports(FILE *file,
                                           EZrAotBackendKind backendKind,
                                           const TZrChar *moduleName,
                                           TZrUInt32 inputKind,
                                           const TZrChar *inputHash,
                                           const SZrAotFunctionTable *functionTable,
                                           const SZrAotWriterOptions *options,
                                           TZrUInt32 callBindingRowCount,
                                           TZrBool stripGeneratedSymbols);

#endif
