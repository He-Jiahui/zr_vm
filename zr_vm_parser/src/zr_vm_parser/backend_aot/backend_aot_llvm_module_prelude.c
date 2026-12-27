/* 将运行时契约、ABI 类型和模块输入元数据写成可链接的 LLVM 文本前导。 */
#include "backend_aot/backend_aot_llvm_module_prelude.h"

#include <string.h>

#include "backend_aot/backend_aot_llvm_target.h"
#include "zr_vm_core/stack.h"

static const TZrChar *backend_aot_llvm_runtime_contract_name(TZrUInt32 contractBit) {
    return backend_aot_exec_ir_runtime_contract_name(contractBit);
}

static TZrUInt32 backend_aot_llvm_runtime_contract_count(TZrUInt32 runtimeContracts) {
    return backend_aot_exec_ir_runtime_contract_count(runtimeContracts);
}

void backend_aot_write_llvm_contracts(FILE *file, TZrUInt32 runtimeContracts) {
    if (runtimeContracts & ZR_AOT_RUNTIME_CONTRACT_REFLECTION_TYPEOF) {
        fprintf(file, "declare i1 @ZrCore_Reflection_TypeOfValue(ptr, ptr, ptr)\n");
    }
    if (runtimeContracts & ZR_AOT_RUNTIME_CONTRACT_FUNCTION_PRECALL) {
        fprintf(file,
                "declare ptr @ZrCore_Function_PreCall(ptr, ptr, i%u, ptr)\n",
                (unsigned)backend_aot_llvm_target_layout()->pointerSize * 8u);
    }
    if (runtimeContracts & ZR_AOT_RUNTIME_CONTRACT_OWNERSHIP_BORROW) {
        fprintf(file, "declare i1 @ZrCore_Ownership_BorrowValue(ptr, ptr, ptr)\n");
    }
    if (runtimeContracts & ZR_AOT_RUNTIME_CONTRACT_OWNERSHIP_LOAN) {
        fprintf(file, "declare i1 @ZrCore_Ownership_LoanValue(ptr, ptr, ptr)\n");
    }
    if (runtimeContracts & ZR_AOT_RUNTIME_CONTRACT_OWNERSHIP_RETURN_LOAN) {
        fprintf(file, "declare i1 @ZrCore_Ownership_ReturnLoanValue(ptr, ptr, ptr)\n");
    }
    if (runtimeContracts & ZR_AOT_RUNTIME_CONTRACT_OWNERSHIP_SHARE) {
        fprintf(file, "declare i64 @ZrCore_Ownership_NativeShare(ptr)\n");
    }
    if (runtimeContracts & ZR_AOT_RUNTIME_CONTRACT_OWNERSHIP_DEGRADE) {
        fprintf(file, "declare i64 @ZrCore_Ownership_NativeDegrade(ptr)\n");
    }
    if (runtimeContracts & ZR_AOT_RUNTIME_CONTRACT_OWNERSHIP_DETACH) {
        fprintf(file, "declare i1 @ZrCore_Ownership_DetachValue(ptr, ptr, ptr)\n");
    }
    if (runtimeContracts & ZR_AOT_RUNTIME_CONTRACT_OWNERSHIP_WAKE) {
        fprintf(file, "declare i1 @ZrCore_Ownership_WakeValue(ptr, ptr, ptr)\n");
    }
    if (runtimeContracts & ZR_AOT_RUNTIME_CONTRACT_ITER_INIT) {
        fprintf(file, "declare i1 @ZrCore_Object_IterInit(ptr, ptr, ptr)\n");
    }
    if (runtimeContracts & ZR_AOT_RUNTIME_CONTRACT_ITER_MOVE_NEXT) {
        fprintf(file, "declare i1 @ZrCore_Object_IterMoveNext(ptr, ptr, ptr)\n");
    }
}

void backend_aot_write_runtime_contract_array_llvm(FILE *file, TZrUInt32 runtimeContracts) {
    TZrUInt32 contractBit;

    fprintf(file, "; runtimeContracts:");
    for (contractBit = 1; contractBit <= ZR_AOT_RUNTIME_CONTRACT_OWNERSHIP_RETURN_LOAN; contractBit <<= 1) {
        if ((runtimeContracts & contractBit) == 0) {
            continue;
        }
        fprintf(file, " %s", backend_aot_llvm_runtime_contract_name(contractBit));
    }
    fprintf(file, "\n");
}

void backend_aot_write_runtime_contract_globals_llvm(FILE *file, TZrUInt32 runtimeContracts) {
    TZrUInt32 contractBit;
    TZrUInt32 contractCount;
    TZrUInt32 contractIndex = 0;

    if (file == ZR_NULL) {
        return;
    }

    contractCount = backend_aot_llvm_runtime_contract_count(runtimeContracts);
    for (contractBit = 1; contractBit <= ZR_AOT_RUNTIME_CONTRACT_OWNERSHIP_RETURN_LOAN; contractBit <<= 1) {
        const TZrChar *contractName;

        if ((runtimeContracts & contractBit) == 0) {
            continue;
        }

        contractName = backend_aot_llvm_runtime_contract_name(contractBit);
        fprintf(file,
                "@zr_aot_runtime_contract_%u = private unnamed_addr constant [%llu x i8] c\"%s\\00\"\n",
                (unsigned)contractIndex,
                (unsigned long long)(strlen(contractName) + 1),
                contractName);
        contractIndex++;
    }

    fprintf(file, "@zr_aot_runtime_contracts = private constant [%u x ptr] [", (unsigned)(contractCount + 1));
    contractIndex = 0;
    for (contractBit = 1; contractBit <= ZR_AOT_RUNTIME_CONTRACT_OWNERSHIP_RETURN_LOAN; contractBit <<= 1) {
        if ((runtimeContracts & contractBit) == 0) {
            continue;
        }

        if (contractIndex > 0) {
            fprintf(file, ", ");
        }
        fprintf(file, "ptr @zr_aot_runtime_contract_%u", (unsigned)contractIndex);
        contractIndex++;
    }
    if (contractIndex > 0) {
        fprintf(file, ", ");
    }
    fprintf(file, "ptr null]\n");
}

/* Text of a c"..." constant; quotes, backslashes and non-printable bytes need escapes. */
void backend_aot_llvm_write_escaped(FILE *file, const TZrChar *text) {
    for (; *text != '\0'; ++text) {
        TZrByte value = (TZrByte)*text;
        if (value < 0x20u || value > 0x7Eu || value == '"' || value == '\\') {
            fprintf(file, "\\%02X", (unsigned)value);
        } else {
            fputc((int)value, file);
        }
    }
}

static void backend_aot_llvm_write_string_global(FILE *file, const TZrChar *symbol, const TZrChar *text) {
    fprintf(file,
            "@%s = private unnamed_addr constant [%llu x i8] c\"",
            symbol,
            (unsigned long long)(strlen(text) + 1u));
    backend_aot_llvm_write_escaped(file, text);
    fprintf(file, "\\00\"\n");
}

void backend_aot_write_embedded_blob_llvm(FILE *file, const TZrByte *blob, TZrSize blobLength) {
    TZrSize index;

    if (file == ZR_NULL || blob == ZR_NULL || blobLength == 0) {
        return;
    }

    fprintf(file, "@zr_aot_embedded_module_blob = private constant [%llu x i8] [\n",
            (unsigned long long)blobLength);
    for (index = 0; index < blobLength; index++) {
        fprintf(file, "  i8 %u", (unsigned)blob[index]);
        if (index + 1 < blobLength) {
            fprintf(file, ",");
        }
        if ((index % 16) == 15 || index + 1 == blobLength) {
            fprintf(file, "\n");
        } else {
            fprintf(file, " ");
        }
    }
    fprintf(file, "]\n");
}

void backend_aot_write_llvm_runtime_helper_decls(FILE *file) {
    if (file == ZR_NULL) {
        return;
    }

    fprintf(file, "declare void @ZrCore_Value_CopySlow(ptr, ptr, ptr)\n");
    fprintf(file, "declare void @ZrCore_Ownership_ReleaseValue(ptr, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_BeginGeneratedFunction(ptr, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_BeginInstruction(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare void @ZrLibrary_AotRuntime_SafePoint(ptr, ptr)\n");
    fprintf(file, "declare void @ZrLibrary_AotRuntime_PauseScalarCalls(ptr, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_CopyConstant(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SetConstant(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_CreateClosure(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_AsyncStart(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_AwaitTask(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_GetSubFunction(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_GetClosureValue(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SetClosureValue(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_CopyStack(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_GetStack(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ResetStackNull(ptr, ptr, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ResetStackNull2(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_GetGlobal(ptr, ptr, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_CreateObject(ptr, ptr, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_CreateObjectWithCapacity(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_CreateInstance(ptr, ptr, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_CreateArray(ptr, ptr, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_CreateArrayWithLength(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_CreateInlineArray(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_BindInlineArrayElementPlace(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_TypeOf(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ToBool(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ToObject(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ToStruct(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ToUInt(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ToFloat(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_MetaGet(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_MetaSet(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_MetaGetCached(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_MetaSetCached(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_MetaGetStaticCached(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_MetaSetStaticCached(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_PropertyReferenceCreateMember(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_PropertyReferenceCreateIndex(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_PropertyReferenceCreateLocal(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_PropertyReferenceLoad(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_PropertyReferenceStore(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_OwnUnique(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_OwnBorrow(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_OwnLoan(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_OwnReturnLoan(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_OwnShare(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_OwnDegrade(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_OwnDetach(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_OwnIntoGcBox(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_OwnReturnToGc(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_OwnWake(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_OwnDrop(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalEqual(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalNotEqual(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalEqualBool(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalNotEqualBool(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalEqualSigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalNotEqualSigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalEqualUnsigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalNotEqualUnsigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalEqualFloat(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalNotEqualFloat(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalEqualString(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalNotEqualString(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalNot(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalAnd(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalOr(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalGreaterSigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalGreaterUnsigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalGreaterFloat(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalLessSigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalLessUnsigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalLessFloat(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalGreaterEqualSigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalGreaterEqualUnsigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalGreaterEqualFloat(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalLessEqualSigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalLessEqualUnsigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_LogicalLessEqualFloat(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_IsTruthy(ptr, ptr, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ShouldJumpIfGreaterSigned(ptr, ptr, i32, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ShouldJumpIfLessEqualSigned(ptr, ptr, i32, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ShouldJumpIfNotEqualSigned(ptr, ptr, i32, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ShouldJumpIfNotEqualSignedConst(ptr, ptr, i32, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ShouldJumpIfGreaterEqualSignedConst(ptr, ptr, i32, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ShouldJumpIfGreaterSignedConst(ptr, ptr, i32, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_Add(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_AddFloat(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_AddFloatConst(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_MulFloatConst(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_Sub(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SubFloat(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_Mul(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_AddInt(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_AddIntConst(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SubInt(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SubIntConst(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_AddSigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_AddSignedConst(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_AddSignedModConst(ptr, ptr, i32, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_AddUnsigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_AddUnsignedConst(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SubSigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SubSignedConst(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SubUnsigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SubUnsignedConst(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_BitwiseNot(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_BitwiseAnd(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_BitwiseOr(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_BitwiseXor(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_BitwiseShiftLeft(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_BitwiseShiftRight(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_MulSigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_MulSignedConst(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_MulUnsigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_MulUnsignedConst(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_MulFloat(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_Div(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_DivSigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_DivSignedConst(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_DivUnsigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_DivUnsignedConst(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_DivFloat(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_Mod(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ModSignedConst(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ModUnsigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ModUnsignedConst(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ModFloat(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_Pow(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_PowSigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_PowUnsigned(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_PowFloat(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ShiftLeft(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ShiftLeftInt(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ShiftRight(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ShiftRightInt(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_Neg(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ToString(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_GetMember(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SetMember(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_GetMemberSlot(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SetMemberSlot(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SetMemberSlotNull(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_GetByIndex(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SetByIndex(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SuperArrayBindItems(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SuperArrayGetIntBoundItems(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SuperArraySetIntBoundItems(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SuperArrayGetInt(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SuperArraySetInt(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SuperArrayAddInt(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SuperArrayAddInt4(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SuperArrayAddInt4Const(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SuperArrayFillInt4Const(ptr, ptr, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_IterInit(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_IterMoveNext(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_IterCurrent(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_IterMoveNextJumpIfFalse(ptr, ptr, i32, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_PrepareDirectCall(ptr, ptr, i32, i32, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_PrepareMetaCall(ptr, ptr, i32, i32, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_PrepareStaticDirectCall(ptr, ptr, i32, i32, i32, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_CallPreparedOrGeneric(ptr, ptr, ptr, i32, i32, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_CallPreparedOrGenericWithResume(ptr, ptr, ptr, i32, i32, i32, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_CompletePreparedDirectCallWithResume(ptr, ptr, ptr, i1 zeroext, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_FinishDirectCall(ptr, ptr, ptr, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_CallSpread(ptr, ptr, i32, i32, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_CallOptionalReceiver(ptr, ptr, i32, i32, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_Try(ptr, ptr, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_EndTry(ptr, ptr, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_Throw(ptr, ptr, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_RaiseArithmeticFault(ptr, ptr, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_TakeArithmeticResume(ptr, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_RequireNonNull(ptr, ptr, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_IsNull(ptr, ptr, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_Catch(ptr, ptr, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_EndFinally(ptr, ptr, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SetPendingReturn(ptr, ptr, i32, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SetPendingBreak(ptr, ptr, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_SetPendingContinue(ptr, ptr, i32, ptr)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_MarkToBeClosed(ptr, ptr, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_MarkCloseProxy(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_CloseScope(ptr, ptr, i32)\n");
    fprintf(file, "declare i1 @ZrLibrary_AotRuntime_ToInt(ptr, ptr, i32, i32)\n");
    fprintf(file, "declare i64 @ZrLibrary_AotRuntime_Return(ptr, ptr, i32, i1 zeroext)\n");
    fprintf(file, "declare i64 @ZrLibrary_AotRuntime_FailGeneratedFunction(ptr, ptr)\n");
    fprintf(file, "declare i64 @ZrLibrary_AotRuntime_ReportUnsupportedInstruction(ptr, i32, i32, i32)\n");
}

void backend_aot_llvm_write_module_prelude(FILE *file,
                                           const SZrAotExecIrModule *module,
                                           const TZrChar *moduleName,
                                           const TZrChar *inputHash,
                                           const SZrAotWriterOptions *options) {
    if (file == ZR_NULL || module == ZR_NULL || moduleName == ZR_NULL || inputHash == ZR_NULL) {
        return;
    }

    backend_aot_write_llvm_contracts(file, module->runtimeContracts);
    backend_aot_write_runtime_contract_array_llvm(file, module->runtimeContracts);
    fprintf(file, "\n");
    backend_aot_write_instruction_listing(file, "; ", module);
    backend_aot_llvm_write_string_global(file, "zr_aot_module_name", moduleName);
    backend_aot_llvm_write_string_global(file, "zr_aot_input_hash", inputHash);
    backend_aot_write_runtime_contract_globals_llvm(file, module->runtimeContracts);
    backend_aot_write_embedded_blob_llvm(file,
                                         options != ZR_NULL ? options->embeddedModuleBlob : ZR_NULL,
                                         options != ZR_NULL ? options->embeddedModuleBlobLength : 0);
    fprintf(file, "%%SZrTypeValue = type { [%llu x i8] }\n", (unsigned long long)backend_aot_llvm_target_layout()->valueSize);
    fprintf(file, "%%SZrTypeValueOnStack = type { [%llu x i8] }\n",
            (unsigned long long)backend_aot_llvm_target_layout()->slotSize);
    fprintf(file,
            "%%ZrAotGeneratedFrame = type { ptr, ptr, ptr, ptr, i32, i32, i32, i32, i32, i32, i8, ptr, ptr, ptr, i32, ptr, ptr, i32, i32, ptr, ptr }\n");
    fprintf(file, "%%ZrAotGeneratedDirectCall = type { ptr, ptr, ptr, i32, i32, i32, i32, i32, i1, i1 }\n");
    fprintf(file,
            "%%SZrFfiAggregateFieldContract = type { [32 x i8], i32, i32, i32, i32 }\n"
            "%%SZrFfiTypeContract = type { i32, i32, i32, i64, i64, i32, i32, i32 }\n"
            "%%SZrFfiParameterContract = type { %%SZrFfiTypeContract, i32, i32, i32, i8, i32 }\n"
            "%%SZrFfiSignatureContract = type { i32, i32, i32, [64 x i8], i64, i32, i32, i32, i32, i32, i32, i8, i32, %%SZrFfiTypeContract, [32 x %%SZrFfiParameterContract], i32, [64 x %%SZrFfiAggregateFieldContract], i64 }\n"
            "%%SZrFfiCallableParameterContract = type { i64, i32, i32, i32, i32, i8, i32 }\n"
            "%%SZrFfiCallableContract = type { i32, [32 x %%SZrFfiCallableParameterContract], i64, i32, i32, i8, i64 }\n"
            "%%SZrFfiSourceMapping = type { [512 x i8], i64, i64, i32, i32, i32, i32 }\n"
            "%%SZrNativeImportContract = type { i32, [512 x i8], [128 x i8], i64, i64, %%SZrFfiCallableContract, i32, i64, %%SZrFfiSourceMapping, %%SZrFfiSignatureContract }\n"
            "%%SZrAotNativeImportRange = type { i32, i32 }\n"
            "%%SZrAotCodeRegistration = type { i32, ptr, ptr, i32, ptr, i32, ptr, i32, ptr, i32, ptr, i32, ptr, i32, ptr, i32, ptr, i32, ptr, i32, ptr, i32, ptr, i32, i32, ptr }\n");
    fprintf(file,
            "%%ZrAotCompiledModule = type { i32, i32, ptr, i32, ptr, ptr, ptr, i%u, ptr, i32, ptr, ptr, i32, ptr, i32, ptr, i32, ptr, i32, ptr, i32, ptr, i32, ptr, i32, ptr, i32, ptr, i32, ptr, ptr, i32, i32, ptr }\n",
            (unsigned)backend_aot_llvm_target_layout()->pointerSize * 8u);
    fprintf(file, "\n");
}
