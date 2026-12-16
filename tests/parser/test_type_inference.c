//
// Created by Auto on 2025/01/XX.
//

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "unity.h"
#include "zr_vm_common/zr_common_conf.h"
#include "zr_vm_core/function.h"
#include "zr_vm_core/global.h"
#include "zr_vm_lib_container/module.h"
#include "zr_vm_lib_iteration/module.h"
#include "zr_vm_lib_math/module.h"
#include "zr_vm_lib_system/module.h"
#include "zr_vm_lib_ffi/module.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/value.h"
#include "zr_vm_parser.h"
#include "zr_vm_parser/ast.h"
#include "zr_vm_parser/compiler.h"
#include "zr_vm_parser/semantic.h"
#include "zr_vm_parser/semantic_facts.h"
#include "zr_vm_parser/semantic_query.h"
#include "zr_vm_parser/type_inference.h"
#include "zr_vm_library/native_registry.h"
#include "test_support.h"
#include "compiler/tool/compile_tool_binding.h"
#include "compiler/compiler_internal.h"
#include "type_inference/type_inference_internal.h"

extern void ZrParser_Expression_Compile(SZrCompilerState *cs, SZrAstNode *node);
extern void ZrParser_Statement_Compile(SZrCompilerState *cs, SZrAstNode *node);

// 测试日志宏（符合测试规范）
#define TEST_START(summary)                                                                                            \
    do {                                                                                                               \
        printf("Unit Test - %s\n", summary);                                                                           \
        fflush(stdout);                                                                                                \
    } while (0)

#define TEST_INFO(summary, details)                                                                                    \
    do {                                                                                                               \
        printf("Testing %s:\n %s\n", summary, details);                                                                \
        fflush(stdout);                                                                                                \
    } while (0)

#define TEST_PASS_CUSTOM(timer, summary)                                                                               \
    do {                                                                                                               \
        double elapsed = ((double) (timer.endTime - timer.startTime) / CLOCKS_PER_SEC) * 1000.0;                       \
        printf("Pass - Cost Time:%.3fms - %s\n", elapsed, summary);                                                    \
        fflush(stdout);                                                                                                \
    } while (0)

#define TEST_FAIL_CUSTOM(timer, summary, reason)                                                                       \
    do {                                                                                                               \
        double elapsed = ((double) (timer.endTime - timer.startTime) / CLOCKS_PER_SEC) * 1000.0;                       \
        printf("Fail - Cost Time:%.3fms - %s:\n %s\n", elapsed, summary, reason);                                      \
        fflush(stdout);                                                                                                \
    } while (0)

#define TEST_DIVIDER()                                                                                                 \
    do {                                                                                                               \
        printf("----------\n");                                                                                        \
        fflush(stdout);                                                                                                \
    } while (0)

#define TEST_MODULE_DIVIDER()                                                                                          \
    do {                                                                                                               \
        printf("==========\n");                                                                                        \
        fflush(stdout);                                                                                                \
    } while (0)

#ifndef ZR_ARRAY_COUNT
#define ZR_ARRAY_COUNT(value) (sizeof(value) / sizeof((value)[0]))
#endif

static const ZrLibMethodDescriptor kProbeReadableMethods[] = {
        {
                .name = "read",
                .minArgumentCount = 0,
                .maxArgumentCount = 0,
                .callback = ZR_NULL,
                .returnTypeName = "int",
                .documentation = "Read the current value.",
                .isStatic = ZR_FALSE,
                .parameters = ZR_NULL,
                .parameterCount = 0,
        },
};

static const ZrLibMethodDescriptor kProbeStreamReadableMethods[] = {
        {
                .name = "available",
                .minArgumentCount = 0,
                .maxArgumentCount = 0,
                .callback = ZR_NULL,
                .returnTypeName = "int",
                .documentation = "Return the available item count.",
                .isStatic = ZR_FALSE,
                .parameters = ZR_NULL,
                .parameterCount = 0,
        },
};

static const ZrLibParameterDescriptor kProbeConfigureParameters[] = {
        {"mode", "NativeMode", "The mode to apply."},
};

static const ZrLibGenericParameterDescriptor kProbeEchoGenericParameters[] = {
        {"T", "The echoed value type.", ZR_NULL, 0},
};

static const ZrLibParameterDescriptor kProbeEchoParameters[] = {
        {"value", "T", "The value returned with its inferred type."},
};

static const ZrLibParameterDescriptor kProbeNamelessEchoParameters[] = {
        {ZR_NULL, "T", "An intentionally incomplete callable parameter."},
};

static const ZrLibMethodDescriptor kProbeDeviceMethods[] = {
        {
                .name = "configure",
                .minArgumentCount = 1,
                .maxArgumentCount = 1,
                .callback = ZR_NULL,
                .returnTypeName = "NativeMode",
                .documentation = "Apply a new device mode.",
                .isStatic = ZR_FALSE,
                .parameters = kProbeConfigureParameters,
                .parameterCount = ZR_ARRAY_COUNT(kProbeConfigureParameters),
        },
        {
                .name = "echo",
                .minArgumentCount = 1,
                .maxArgumentCount = 1,
                .callback = ZR_NULL,
                .returnTypeName = "T",
                .documentation = "Return a value through an unconstrained method generic.",
                .isStatic = ZR_FALSE,
                .parameters = kProbeEchoParameters,
                .parameterCount = ZR_ARRAY_COUNT(kProbeEchoParameters),
                .genericParameters = kProbeEchoGenericParameters,
                .genericParameterCount = ZR_ARRAY_COUNT(kProbeEchoGenericParameters),
        },
        {
                .name = "namelessEcho",
                .minArgumentCount = 1,
                .maxArgumentCount = 1,
                .callback = ZR_NULL,
                .returnTypeName = "T",
                .documentation = "Incomplete generic descriptor used to verify unavailable projection.",
                .isStatic = ZR_FALSE,
                .parameters = kProbeNamelessEchoParameters,
                .parameterCount = ZR_ARRAY_COUNT(kProbeNamelessEchoParameters),
                .genericParameters = kProbeEchoGenericParameters,
                .genericParameterCount = ZR_ARRAY_COUNT(kProbeEchoGenericParameters),
        },
};

static const ZrLibParameterDescriptor kProbeLookupParameters[] = {
        {"key", "K", "The lookup key."},
};

static const ZrLibMethodDescriptor kProbeLookupMethods[] = {
        {
                .name = "lookup",
                .minArgumentCount = 1,
                .maxArgumentCount = 1,
                .callback = ZR_NULL,
                .returnTypeName = "V",
                .documentation = "Resolve a value from the lookup table.",
                .isStatic = ZR_FALSE,
                .parameters = kProbeLookupParameters,
                .parameterCount = ZR_ARRAY_COUNT(kProbeLookupParameters),
        },
};

static const ZrLibParameterDescriptor kProbeCreateDeviceParameters[] = {
        {"mode", "NativeMode", "The initial device mode."},
};

static const ZrLibFunctionDescriptor kProbeNativeFunctions[] = {
        {
                .name = "createDevice",
                .minArgumentCount = 1,
                .maxArgumentCount = 1,
                .callback = ZR_NULL,
                .returnTypeName = "NativeDevice",
                .documentation = "Create a native device.",
                .parameters = kProbeCreateDeviceParameters,
                .parameterCount = ZR_ARRAY_COUNT(kProbeCreateDeviceParameters),
        },
};

static const TZrChar *kProbeDeviceImplements[] = {
        "NativeStreamReadable",
};

static const ZrLibFieldDescriptor kProbeDeviceFields[] = {
        ZR_LIB_FIELD_DESCRIPTOR_INIT("mode", "NativeMode", "The current device mode."),
};

static const ZrLibEnumMemberDescriptor kProbeModeMembers[] = {
        {"Off", ZR_LIB_CONSTANT_KIND_INT, 0, 0.0, ZR_NULL, ZR_FALSE, "Disabled mode."},
        {"On", ZR_LIB_CONSTANT_KIND_INT, 1, 0.0, ZR_NULL, ZR_FALSE, "Enabled mode."},
};

static const ZrLibFieldDescriptor kProbeBoxFields[] = {
        ZR_LIB_FIELD_DESCRIPTOR_INIT("value", "T", "The boxed value."),
};

static const ZrLibMethodDescriptor kProbeBoxMethods[] = {
        {
                .name = "getValue",
                .minArgumentCount = 0,
                .maxArgumentCount = 0,
                .callback = ZR_NULL,
                .returnTypeName = "T",
                .documentation = "Return the boxed value.",
                .isStatic = ZR_FALSE,
        },
};

static const ZrLibGenericParameterDescriptor kProbeBoxGenericParameters[] = {
        {
                .name = "T",
                .documentation = "The boxed element type.",
        },
};

static const TZrChar *kProbeLookupKeyConstraints[] = {
        "NativeReadable",
        "NativeStreamReadable",
};

static const ZrLibGenericParameterDescriptor kProbeLookupGenericParameters[] = {
        {
                .name = "K",
                .documentation = "The lookup key type.",
                .constraintTypeNames = kProbeLookupKeyConstraints,
                .constraintTypeCount = ZR_ARRAY_COUNT(kProbeLookupKeyConstraints),
        },
        {
                .name = "V",
                .documentation = "The lookup value type.",
        },
};

static const ZrLibTypeDescriptor kProbeNativeTypes[] = {
        {
                .name = "NativeReadable",
                .prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE,
                .methods = kProbeReadableMethods,
                .methodCount = ZR_ARRAY_COUNT(kProbeReadableMethods),
                .documentation = "Readable interface.",
                .allowValueConstruction = ZR_FALSE,
                .allowBoxedConstruction = ZR_FALSE,
                .constructorSignature = "NativeReadable()",
                .genericParameters = ZR_NULL,
                .genericParameterCount = 0,
        },
        {
                .name = "NativeStreamReadable",
                .prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE,
                .methods = kProbeStreamReadableMethods,
                .methodCount = ZR_ARRAY_COUNT(kProbeStreamReadableMethods),
                .documentation = "Stream-readable interface.",
                .extendsTypeName = "NativeReadable",
                .allowValueConstruction = ZR_FALSE,
                .allowBoxedConstruction = ZR_FALSE,
                .constructorSignature = "NativeStreamReadable()",
                .genericParameters = ZR_NULL,
                .genericParameterCount = 0,
        },
        {
                .name = "NativeMode",
                .prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_ENUM,
                .documentation = "Device mode enum.",
                .enumMembers = kProbeModeMembers,
                .enumMemberCount = ZR_ARRAY_COUNT(kProbeModeMembers),
                .enumValueTypeName = "int",
                .allowValueConstruction = ZR_TRUE,
                .allowBoxedConstruction = ZR_TRUE,
                .constructorSignature = "NativeMode(value: int)",
                .genericParameters = ZR_NULL,
                .genericParameterCount = 0,
        },
        {
                .name = "NativeDevice",
                .prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_CLASS,
                .fields = kProbeDeviceFields,
                .fieldCount = ZR_ARRAY_COUNT(kProbeDeviceFields),
                .methods = kProbeDeviceMethods,
                .methodCount = ZR_ARRAY_COUNT(kProbeDeviceMethods),
                .documentation = "Concrete device type.",
                .implementsTypeNames = kProbeDeviceImplements,
                .implementsTypeCount = ZR_ARRAY_COUNT(kProbeDeviceImplements),
                .allowValueConstruction = ZR_TRUE,
                .allowBoxedConstruction = ZR_TRUE,
                .constructorSignature = "NativeDevice()",
                .genericParameters = ZR_NULL,
                .genericParameterCount = 0,
        },
        {
                .name = "NativeBox",
                .prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_CLASS,
                .fields = kProbeBoxFields,
                .fieldCount = ZR_ARRAY_COUNT(kProbeBoxFields),
                .methods = kProbeBoxMethods,
                .methodCount = ZR_ARRAY_COUNT(kProbeBoxMethods),
                .documentation = "Open generic native box type.",
                .allowValueConstruction = ZR_TRUE,
                .allowBoxedConstruction = ZR_TRUE,
                .constructorSignature = "NativeBox(value: T)",
                .genericParameters = kProbeBoxGenericParameters,
                .genericParameterCount = ZR_ARRAY_COUNT(kProbeBoxGenericParameters),
        },
        {
                .name = "NativeLookup",
                .prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_CLASS,
                .methods = kProbeLookupMethods,
                .methodCount = ZR_ARRAY_COUNT(kProbeLookupMethods),
                .documentation = "Open generic native lookup type.",
                .allowValueConstruction = ZR_TRUE,
                .allowBoxedConstruction = ZR_TRUE,
                .constructorSignature = "NativeLookup()",
                .genericParameters = kProbeLookupGenericParameters,
                .genericParameterCount = ZR_ARRAY_COUNT(kProbeLookupGenericParameters),
        },
};

static const ZrLibModuleDescriptor kProbeNativeModuleDescriptor = {
        .abiVersion = ZR_VM_NATIVE_PLUGIN_ABI_VERSION,
        .moduleName = "probe.native_shapes",
        .constants = ZR_NULL,
        .constantCount = 0,
        .functions = kProbeNativeFunctions,
        .functionCount = ZR_ARRAY_COUNT(kProbeNativeFunctions),
        .types = kProbeNativeTypes,
        .typeCount = ZR_ARRAY_COUNT(kProbeNativeTypes),
        .typeHints = ZR_NULL,
        .typeHintCount = 0,
        .typeHintsJson = ZR_NULL,
        .documentation = "Native test module containing interface, enum and implements metadata.",
        .moduleLinks = ZR_NULL,
        .moduleLinkCount = 0,
        .moduleVersion = "1.0.0",
        .minRuntimeAbi = ZR_VM_NATIVE_RUNTIME_ABI_VERSION,
        .requiredCapabilities = 0,
};

// 创建测试用的SZrState
static SZrState *create_test_state(void) {
    SZrState *mainState = ZrTests_State_Create(ZR_NULL);

    if (mainState != ZR_NULL && mainState->global != ZR_NULL) {
        ZrVmLibIteration_Register(mainState->global);
        ZrVmLibContainer_Register(mainState->global);
        ZrVmLibMath_Register(mainState->global);
        ZrVmLibSystem_Register(mainState->global);
        ZrVmLibFfi_Register(mainState->global);
    }

    return mainState;
}

static TZrBool register_probe_native_module(SZrState *state) {
    if (state == ZR_NULL || state->global == ZR_NULL) {
        return ZR_FALSE;
    }

    return ZrLibrary_NativeRegistry_RegisterModule(state->global, &kProbeNativeModuleDescriptor);
}

// 销毁测试用的SZrState
static void destroy_test_state(SZrState *state) {
    if (state != ZR_NULL) {
        ZrTests_State_Destroy(state);
    }
}

// 创建测试用的编译器状态
static SZrCompilerState *create_test_compiler_state(SZrState *state) {
    if (state == ZR_NULL) {
        return ZR_NULL;
    }

    SZrCompilerState *cs = (SZrCompilerState *) malloc(sizeof(SZrCompilerState));
    if (cs == ZR_NULL) {
        return ZR_NULL;
    }

    ZrParser_CompilerState_Init(cs, state);
    return cs;
}

// 销毁测试用的编译器状态
static void destroy_test_compiler_state(SZrCompilerState *cs) {
    if (cs == ZR_NULL) {
        return;
    }

    if (cs->topLevelFunction != ZR_NULL && cs->topLevelFunction != cs->currentFunction) {
        ZrCore_Function_Free(cs->state, cs->topLevelFunction);
        cs->topLevelFunction = ZR_NULL;
    }

    if (cs->currentFunction != ZR_NULL) {
        ZrCore_Function_Free(cs->state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
    }

    ZrParser_CompilerState_Free(cs);
    free(cs);
}

static void ensure_test_root_scope(SZrCompilerState *cs) {
    SZrScope scope;

    TEST_ASSERT_NOT_NULL(cs);
    TEST_ASSERT_NOT_NULL(cs->state);

    if (cs->scopeStack.length != 0) {
        return;
    }

    memset(&scope, 0, sizeof(scope));
    scope.startVarIndex = cs->localVarCount;
    scope.parentCompiler = cs->currentFunction != ZR_NULL ? cs : ZR_NULL;
    ZrCore_Array_Push(cs->state, &cs->scopeStack, &scope);
}

static void compile_test_top_level_statement(SZrCompilerState *cs, SZrAstNode *node) {
    TEST_ASSERT_NOT_NULL(cs);
    TEST_ASSERT_NOT_NULL(node);

    if (cs->currentFunction == ZR_NULL) {
        cs->currentFunction = ZrCore_Function_New(cs->state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
    }

    cs->isScriptLevel = ZR_TRUE;
    if (cs->scopeStack.length == 0) {
        ensure_test_root_scope(cs);
    }

    switch (node->type) {
        case ZR_AST_INTERFACE_DECLARATION:
            ZrParser_Compiler_CompileInterfaceDeclaration(cs, node);
            break;
        case ZR_AST_CLASS_DECLARATION:
            ZrParser_Compiler_CompileClassDeclaration(cs, node);
            break;
        case ZR_AST_STRUCT_DECLARATION:
            ZrParser_Compiler_CompileStructDeclaration(cs, node);
            break;
        default:
            ZrParser_Statement_Compile(cs, node);
            break;
    }
}

static SZrString *create_test_string(SZrState *state, const char *value) {
    if (state == ZR_NULL || value == ZR_NULL) {
        return ZR_NULL;
    }

    return ZrCore_String_CreateFromNative(state, (TZrNativeString)value);
}

typedef struct SZrImportTestFixtureSource {
    const TZrChar *moduleName;
    const TZrByte *bytes;
    TZrSize length;
    TZrBool isBinary;
} SZrImportTestFixtureSource;

typedef struct SZrImportTestFixtureReader {
    const TZrByte *bytes;
    TZrSize length;
    TZrBool consumed;
} SZrImportTestFixtureReader;

static SZrImportTestFixtureSource g_single_import_test_fixture = {0};
static const SZrImportTestFixtureSource *g_import_test_fixtures = ZR_NULL;
static TZrSize g_import_test_fixture_count = 0;

static TZrBytePtr import_test_fixture_read(SZrState *state, TZrPtr customData, ZR_OUT TZrSize *size) {
    SZrImportTestFixtureReader *fixture = (SZrImportTestFixtureReader *)customData;
    ZR_UNUSED_PARAMETER(state);

    if (size == ZR_NULL || fixture == ZR_NULL || fixture->consumed || fixture->bytes == ZR_NULL || fixture->length == 0) {
        if (size != ZR_NULL) {
            *size = 0;
        }
        return ZR_NULL;
    }

    fixture->consumed = ZR_TRUE;
    *size = fixture->length;
    return (TZrBytePtr)fixture->bytes;
}

static void import_test_fixture_close(SZrState *state, TZrPtr customData) {
    ZR_UNUSED_PARAMETER(state);

    if (customData != ZR_NULL) {
        free(customData);
    }
}

static TZrBool import_test_fixture_source_loader(SZrState *state,
                                                 TZrNativeString sourcePath,
                                                 TZrNativeString md5,
                                                 SZrIo *io) {
    TZrSize index;

    ZR_UNUSED_PARAMETER(md5);

    if (state == ZR_NULL || sourcePath == ZR_NULL || io == ZR_NULL || g_import_test_fixtures == ZR_NULL ||
        g_import_test_fixture_count == 0) {
        return ZR_FALSE;
    }

    for (index = 0; index < g_import_test_fixture_count; ++index) {
        const SZrImportTestFixtureSource *fixture = &g_import_test_fixtures[index];
        SZrImportTestFixtureReader *reader;

        if (fixture->moduleName == ZR_NULL || strcmp(sourcePath, fixture->moduleName) != 0) {
            continue;
        }

        reader = (SZrImportTestFixtureReader *)malloc(sizeof(*reader));
        if (reader == ZR_NULL) {
            return ZR_FALSE;
        }

        reader->bytes = fixture->bytes;
        reader->length = fixture->length;
        reader->consumed = ZR_FALSE;
        ZrCore_Io_Init(state, io, import_test_fixture_read, import_test_fixture_close, reader);
        io->isBinary = fixture->isBinary;
        return ZR_TRUE;
    }

    return ZR_FALSE;
}

static void install_import_test_fixtures(SZrState *state,
                                         const SZrImportTestFixtureSource *fixtures,
                                         TZrSize fixtureCount) {
    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->global);
    TEST_ASSERT_NOT_NULL(fixtures);
    TEST_ASSERT_TRUE(fixtureCount > 0);

    ZrParser_ToGlobalState_Register(state);
    g_import_test_fixtures = fixtures;
    g_import_test_fixture_count = fixtureCount;
    state->global->sourceLoader = import_test_fixture_source_loader;
}

static void install_import_test_fixture(SZrState *state,
                                        const TZrChar *moduleName,
                                        const TZrByte *bytes,
                                        TZrSize length,
                                        TZrBool isBinary) {
    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(state->global);
    TEST_ASSERT_NOT_NULL(moduleName);
    TEST_ASSERT_NOT_NULL(bytes);
    TEST_ASSERT_TRUE(length > 0);

    g_single_import_test_fixture.moduleName = moduleName;
    g_single_import_test_fixture.bytes = bytes;
    g_single_import_test_fixture.length = length;
    g_single_import_test_fixture.isBinary = isBinary;
    install_import_test_fixtures(state, &g_single_import_test_fixture, 1);
}

static TZrByte *read_test_file_bytes(const TZrChar *path, TZrSize *outLength) {
    FILE *file;
    long fileSize;
    TZrByte *buffer;

    if (path == ZR_NULL || outLength == ZR_NULL) {
        return ZR_NULL;
    }

    file = fopen(path, "rb");
    if (file == ZR_NULL) {
        return ZR_NULL;
    }

    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return ZR_NULL;
    }

    fileSize = ftell(file);
    if (fileSize < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return ZR_NULL;
    }

    buffer = (TZrByte *)malloc((size_t)fileSize);
    if (buffer == ZR_NULL) {
        fclose(file);
        return ZR_NULL;
    }

    if (fileSize > 0 && fread(buffer, 1, (size_t)fileSize, file) != (size_t)fileSize) {
        free(buffer);
        fclose(file);
        return ZR_NULL;
    }

    fclose(file);
    *outLength = (TZrSize)fileSize;
    return buffer;
}

static TZrByte *build_binary_import_fixture(SZrState *state,
                                            const TZrChar *moduleSource,
                                            const TZrChar *binaryPath,
                                            TZrSize *outLength) {
    SZrString *sourceName;
    SZrFunction *function;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(moduleSource);
    TEST_ASSERT_NOT_NULL(binaryPath);
    TEST_ASSERT_NOT_NULL(outLength);

    sourceName = ZrCore_String_Create(state, (TZrNativeString) binaryPath, strlen(binaryPath));
    TEST_ASSERT_NOT_NULL(sourceName);

    function = ZrParser_Source_Compile(state, moduleSource, strlen(moduleSource), sourceName);
    TEST_ASSERT_NOT_NULL(function);
    TEST_ASSERT_TRUE(ZrParser_Writer_WriteBinaryFile(state, function, binaryPath));

    return read_test_file_bytes(binaryPath, outLength);
}

static void init_test_object_type(SZrState *state,
                                  SZrInferredType *type,
                                  const char *typeName,
                                  EZrOwnershipQualifier ownershipQualifier) {
    SZrString *zrTypeName;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(type);
    TEST_ASSERT_NOT_NULL(typeName);

    zrTypeName = create_test_string(state, typeName);
    TEST_ASSERT_NOT_NULL(zrTypeName);

    ZrParser_InferredType_InitFull(state, type, ZR_VALUE_TYPE_OBJECT, ZR_FALSE, zrTypeName);
    type->ownershipQualifier = ownershipQualifier;
}

static void init_test_generic_object_type(SZrState *state,
                                          SZrInferredType *type,
                                          const char *typeName,
                                          const SZrInferredType *argumentType,
                                          EZrOwnershipQualifier ownershipQualifier) {
    SZrInferredType copiedArgument;

    TEST_ASSERT_NOT_NULL(argumentType);

    init_test_object_type(state, type, typeName, ownershipQualifier);
    ZrCore_Array_Init(state, &type->elementTypes, sizeof(SZrInferredType), 1);
    ZrParser_InferredType_Copy(state, &copiedArgument, argumentType);
    ZrCore_Array_Push(state, &type->elementTypes, &copiedArgument);
}

static void init_test_type_prototype(SZrState *state,
                                     SZrTypePrototypeInfo *info,
                                     const char *typeName,
                                     EZrObjectPrototypeType prototypeType) {
    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(info);
    TEST_ASSERT_NOT_NULL(typeName);

    memset(info, 0, sizeof(*info));
    info->name = create_test_string(state, typeName);
    TEST_ASSERT_NOT_NULL(info->name);
    info->type = prototypeType;
    info->accessModifier = ZR_ACCESS_PUBLIC;
    info->isImportedNative = ZR_FALSE;
    info->allowValueConstruction = ZR_TRUE;
    info->allowBoxedConstruction = ZR_TRUE;
    ZrCore_Array_Init(state, &info->inherits, sizeof(SZrString *), 2);
    ZrCore_Array_Init(state, &info->implements, sizeof(SZrString *), 2);
    ZrCore_Array_Init(state, &info->genericParameters, sizeof(SZrTypeGenericParameterInfo), 2);
    ZrCore_Array_Init(state, &info->decorators, sizeof(SZrTypeDecoratorInfo), 1);
    ZrCore_Array_Init(state, &info->members, sizeof(SZrTypeMemberInfo), 4);
}

static void register_test_type_prototype(SZrState *state,
                                         SZrCompilerState *cs,
                                         SZrTypePrototypeInfo *info) {
    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(cs);
    TEST_ASSERT_NOT_NULL(info);
    TEST_ASSERT_NOT_NULL(info->name);

    TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterType(state, cs->typeEnv, info->name));
    ZrCore_Array_Push(state, &cs->typePrototypes, info);
}

static const SZrTypePrototypeInfo *find_test_type_prototype(const SZrCompilerState *cs,
                                                            const char *typeName) {
    TZrSize index;

    if (cs == ZR_NULL || typeName == ZR_NULL) {
        return ZR_NULL;
    }

    for (index = 0; index < cs->typePrototypes.length; index++) {
        const SZrTypePrototypeInfo *info =
                (const SZrTypePrototypeInfo *)ZrCore_Array_Get((SZrArray *)&cs->typePrototypes, index);
        if (info != ZR_NULL &&
            info->name != ZR_NULL &&
            strcmp(ZrCore_String_GetNativeString(info->name), typeName) == 0) {
            return info;
        }
    }

    return ZR_NULL;
}

static const SZrTypeMemberInfo *find_test_type_member(const SZrTypePrototypeInfo *info,
                                                      const char *memberName) {
    TZrSize index;

    if (info == ZR_NULL || memberName == ZR_NULL) {
        return ZR_NULL;
    }

    for (index = 0; index < info->members.length; index++) {
        const SZrTypeMemberInfo *member =
                (const SZrTypeMemberInfo *)ZrCore_Array_Get((SZrArray *)&info->members, index);
        if (member != ZR_NULL &&
            member->name != ZR_NULL &&
            strcmp(ZrCore_String_GetNativeString(member->name), memberName) == 0) {
            return member;
        }
    }

    return ZR_NULL;
}

static TZrUInt32 count_test_type_members(const SZrTypePrototypeInfo *info,
                                         const char *memberName) {
    TZrSize index;
    TZrUInt32 count = 0;

    if (info == ZR_NULL || memberName == ZR_NULL) {
        return 0;
    }

    for (index = 0; index < info->members.length; index++) {
        const SZrTypeMemberInfo *member =
                (const SZrTypeMemberInfo *)ZrCore_Array_Get((SZrArray *)&info->members, index);
        if (member != ZR_NULL &&
            member->name != ZR_NULL &&
            strcmp(ZrCore_String_GetNativeString(member->name), memberName) == 0) {
            count++;
        }
    }

    return count;
}

static void add_test_method_member(SZrState *state,
                                   SZrTypePrototypeInfo *info,
                                   const char *name,
                                   const char *returnTypeName,
                                   EZrOwnershipQualifier receiverQualifier) {
    SZrTypeMemberInfo memberInfo;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(info);
    TEST_ASSERT_NOT_NULL(name);

    memset(&memberInfo, 0, sizeof(memberInfo));
    memberInfo.memberType =
            info->type == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT ? ZR_AST_STRUCT_METHOD : ZR_AST_CLASS_METHOD;
    memberInfo.name = create_test_string(state, name);
    memberInfo.accessModifier = ZR_ACCESS_PUBLIC;
    memberInfo.receiverQualifier = receiverQualifier;
    if (returnTypeName != ZR_NULL) {
        memberInfo.returnTypeName = create_test_string(state, returnTypeName);
        TEST_ASSERT_NOT_NULL(memberInfo.returnTypeName);
    }

    TEST_ASSERT_NOT_NULL(memberInfo.name);
    ZrCore_Array_Push(state, &info->members, &memberInfo);
}

static void add_test_field_member(SZrState *state,
                                  SZrTypePrototypeInfo *info,
                                  const char *name,
                                  const char *fieldTypeName,
                                  EZrOwnershipQualifier ownershipQualifier) {
    SZrTypeMemberInfo memberInfo;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(info);
    TEST_ASSERT_NOT_NULL(name);

    memset(&memberInfo, 0, sizeof(memberInfo));
    memberInfo.memberType =
            info->type == ZR_OBJECT_PROTOTYPE_TYPE_STRUCT ? ZR_AST_STRUCT_FIELD : ZR_AST_CLASS_FIELD;
    memberInfo.name = create_test_string(state, name);
    memberInfo.accessModifier = ZR_ACCESS_PUBLIC;
    memberInfo.ownershipQualifier = ownershipQualifier;
    memberInfo.fieldOffset = 0;
    memberInfo.fieldSize = sizeof(TZrUInt64);
    memberInfo.declarationOrder = (TZrUInt32)info->members.length;
    if (fieldTypeName != ZR_NULL) {
        memberInfo.fieldTypeName = create_test_string(state, fieldTypeName);
        TEST_ASSERT_NOT_NULL(memberInfo.fieldTypeName);
    }

    TEST_ASSERT_NOT_NULL(memberInfo.name);
    ZrCore_Array_Push(state, &info->members, &memberInfo);
}

static void register_test_function_with_one_param(SZrState *state,
                                                  SZrCompilerState *cs,
                                                  const char *functionName,
                                                  EZrValueType returnBaseType,
                                                  const char *returnTypeName,
                                                  EZrValueType paramBaseType,
                                                  const char *paramTypeName,
                                                  EZrOwnershipQualifier paramOwnershipQualifier) {
    SZrInferredType returnType;
    SZrInferredType paramType;
    SZrArray paramTypes;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(cs);
    TEST_ASSERT_NOT_NULL(functionName);

    if (returnTypeName != ZR_NULL) {
        init_test_object_type(state, &returnType, returnTypeName, ZR_OWNERSHIP_QUALIFIER_NONE);
    } else {
        ZrParser_InferredType_Init(state, &returnType, returnBaseType);
    }

    if (paramTypeName != ZR_NULL) {
        init_test_object_type(state, &paramType, paramTypeName, paramOwnershipQualifier);
    } else {
        ZrParser_InferredType_Init(state, &paramType, paramBaseType);
        paramType.ownershipQualifier = paramOwnershipQualifier;
    }

    ZrCore_Array_Init(state, &paramTypes, sizeof(SZrInferredType), 1);
    ZrCore_Array_Push(state, &paramTypes, &paramType);

    TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterFunction(
            state, cs->typeEnv, create_test_string(state, functionName), &returnType, &paramTypes));

    ZrCore_Array_Free(state, &paramTypes);
    ZrParser_InferredType_Free(state, &paramType);
    ZrParser_InferredType_Free(state, &returnType);
}

static const SZrSemanticSymbolRecord *find_semantic_symbol_record(SZrSemanticContext *context,
                                                               const char *name,
                                                               EZrSemanticSymbolKind kind) {
    TZrSize i;

    if (context == ZR_NULL || name == ZR_NULL) {
        return ZR_NULL;
    }

    for (i = 0; i < context->symbols.length; i++) {
        SZrSemanticSymbolRecord *record =
            (SZrSemanticSymbolRecord *)ZrCore_Array_Get(&context->symbols, i);
        TZrNativeString nativeName;
        if (record != ZR_NULL && record->name != ZR_NULL &&
            record->kind == kind) {
            nativeName = ZrCore_String_GetNativeStringShort(record->name);
            if (nativeName != ZR_NULL && strcmp(nativeName, name) == 0) {
            return record;
            }
        }
    }

    return ZR_NULL;
}

static const SZrSemanticOverloadSetRecord *find_semantic_overload_set_record(SZrSemanticContext *context,
                                                                         const char *name) {
    TZrSize i;

    if (context == ZR_NULL || name == ZR_NULL) {
        return ZR_NULL;
    }

    for (i = 0; i < context->overloadSets.length; i++) {
        SZrSemanticOverloadSetRecord *record =
            (SZrSemanticOverloadSetRecord *)ZrCore_Array_Get(&context->overloadSets, i);
        if (record != ZR_NULL && record->name != ZR_NULL) {
            TZrNativeString nativeName = ZrCore_String_GetNativeString(record->name);
            if (nativeName != ZR_NULL && strcmp(nativeName, name) == 0) {
                return record;
            }
        }
    }

    return ZR_NULL;
}

static const SZrSemanticTypeRecord *find_semantic_type_record(SZrSemanticContext *context,
                                                           const char *name,
                                                           EZrSemanticTypeKind kind) {
    TZrSize i;

    if (context == ZR_NULL || name == ZR_NULL) {
        return ZR_NULL;
    }

    for (i = 0; i < context->types.length; i++) {
        SZrSemanticTypeRecord *record =
            (SZrSemanticTypeRecord *)ZrCore_Array_Get(&context->types, i);
        if (record != ZR_NULL && record->name != ZR_NULL && record->kind == kind) {
            TZrNativeString nativeName = ZrCore_String_GetNativeString(record->name);
            if (nativeName != ZR_NULL && strcmp(nativeName, name) == 0) {
                return record;
            }
        }
    }

    return ZR_NULL;
}

// 测试初始化和清理
void setUp(void) {}

void tearDown(void) {}

// ==================== 类型推断测试 ====================

static SZrAstNode *test_type_inference_first_expression(SZrAstNode *ast) {
    SZrAstNode *stmt;

    if (ast == ZR_NULL ||
        ast->type != ZR_AST_SCRIPT ||
        ast->data.script.statements == ZR_NULL ||
        ast->data.script.statements->count == 0) {
        return ZR_NULL;
    }

    stmt = ast->data.script.statements->nodes[0];
    if (stmt == ZR_NULL || stmt->type != ZR_AST_EXPRESSION_STATEMENT) {
        return ZR_NULL;
    }

    return stmt->data.expressionStatement.expr;
}

// 测试整数字面量类型推断
/**
 * ## Summary
 * 在本地测试 State/CompilerState 中解析整数字面量并检查推断结果为 INT64，
 * 将字面量的默认类型合同交付给 type inference suite 的 Unity 用例。
 *
 * ## Returns
 * 正常路径由硬断言检查推断成功及类型，再打印耗时；本函数没有返回值。
 * 两个早期 AST 筛选失败分支只打印本地失败日志后返回，其 Unity 判定缺口见 BUG。
 *
 * ## Constraints and lifecycle
 * CompilerState 借用本例 State，正常路径先释放推断结果、AST 与 CompilerState，
 * 再销毁 State；正常结束计时包含这些清理。硬断言可绕过局部尾部清理，
 * 本目标 tearDown 为空；State 已创建而 CompilerState 创建失败时也存在释放缺口。
 * 本文件的 TEST_FAIL_CUSTOM 是本地宏，不转接公共 ZR_TEST_FAIL；失败计时仍待核实。
 *
 * ## References
 * main 以 RUN_TEST 注册本例；ZrParser_LiteralType_Infer 提供被检查的类型，
 * destroy_test_compiler_state/destroy_test_state 提供普通返回路径的手工释放。
 */
static void test_type_inference_integer_literal(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Integer Literal";

    TEST_START(testSummary);
    timer.startTime = clock();

    SZrState *state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    /* BUG: State 已取得后，CompilerState 的 malloc 可失败；随后的 Unity 硬断言会跳过 State 销毁，且本目标 tearDown 为空。需把 State 所有权交给失败也能到达的回收入口。 */
    SZrCompilerState *cs = create_test_compiler_state(state);
    TEST_ASSERT_NOT_NULL(cs);

    TEST_INFO("Integer literal type inference", "Testing type inference for integer literal: 123");

    // 解析整数表达式
    const char *source = "123;";
    SZrString *sourceName = ZrCore_String_Create(state, "test.zr", 7);
    SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

    if (ast == ZR_NULL || ast->type != ZR_AST_SCRIPT) {
        /* BUG: 本地失败宏只打印，随后正常返回；若此前 Unity 标志为通过且清理完成，本例会被计为通过。需向 Unity 交付这个 AST 拒绝判定。 */
        /* TODO: 此分支未采样 endTime，但本地宏读取零初始化的 endTime；核对失败日志的计时合同并补充有效结束样本。 */
        TEST_FAIL_CUSTOM(timer, testSummary, "Failed to parse integer literal");
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
        return;
    }

    // 获取表达式节点
    SZrAstNode *expr = ZR_NULL;
    if (ast->data.script.statements != ZR_NULL && ast->data.script.statements->count > 0) {
        SZrAstNode *stmt = ast->data.script.statements->nodes[0];
        if (stmt->type == ZR_AST_EXPRESSION_STATEMENT && stmt->data.expressionStatement.expr != ZR_NULL) {
            expr = stmt->data.expressionStatement.expr;
        }
    }

    if (expr == ZR_NULL || expr->type != ZR_AST_INTEGER_LITERAL) {
        /* BUG: 节点筛选失败只调用不标记 Unity 的本地宏后返回；正常清理不会使该失败计入汇总。需明确该分支的 Unity 失败交付。 */
        /* TODO: 此处同样没有结束采样；需与本例另一个早退分支一起核对本地 timer 的使用约束。 */
        TEST_FAIL_CUSTOM(timer, testSummary, "Failed to get integer literal node");
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
        return;
    }

    // 推断类型
    SZrInferredType result;
    TZrBool success = ZrParser_LiteralType_Infer(cs, expr, &result);

    TEST_ASSERT_TRUE(success);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);

    ZrParser_InferredType_Free(state, &result);
    ZrParser_Ast_Free(state, ast);
    destroy_test_compiler_state(cs);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

// 测试小整数字面量仍然默认推断为 int64
static void test_type_inference_small_integer_literal_defaults_to_int64(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Small Integer Literal Defaults To Int64";

    TEST_START(testSummary);
    timer.startTime = clock();

    SZrState *state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    SZrCompilerState *cs = create_test_compiler_state(state);
    TEST_ASSERT_NOT_NULL(cs);

    TEST_INFO("Small integer literal default inference", "Testing type inference for small integer literal: 1");

    const char *source = "1;";
    SZrString *sourceName = ZrCore_String_Create(state, "test.zr", 7);
    SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

    if (ast == ZR_NULL || ast->type != ZR_AST_SCRIPT) {
        TEST_FAIL_CUSTOM(timer, testSummary, "Failed to parse small integer literal");
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
        return;
    }

    SZrAstNode *expr = ZR_NULL;
    if (ast->data.script.statements != ZR_NULL && ast->data.script.statements->count > 0) {
        SZrAstNode *stmt = ast->data.script.statements->nodes[0];
        if (stmt->type == ZR_AST_EXPRESSION_STATEMENT && stmt->data.expressionStatement.expr != ZR_NULL) {
            expr = stmt->data.expressionStatement.expr;
        }
    }

    if (expr == ZR_NULL) {
        TEST_FAIL_CUSTOM(timer, testSummary, "Failed to get small integer literal node");
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
        return;
    }

    SZrInferredType result;
    ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
    TZrBool success = ZrParser_ExpressionType_Infer(cs, expr, &result);

    TEST_ASSERT_TRUE(success);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);

    ZrParser_InferredType_Free(state, &result);
    ZrParser_Ast_Free(state, ast);
    destroy_test_compiler_state(cs);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_records_literal_expression_and_numeric_facts(void) {
    SZrState *state = create_test_state();
    SZrCompilerState *cs = ZR_NULL;
    SZrString *sourceName = ZR_NULL;
    SZrAstNode *ast = ZR_NULL;
    SZrAstNode *expr = ZR_NULL;
    SZrInferredType result;
    const SZrSemanticExpressionFact *expressionFact;
    const SZrSemanticNumericFact *numericFact;
    const char *source = "42;";

    TEST_ASSERT_NOT_NULL(state);
    cs = create_test_compiler_state(state);
    TEST_ASSERT_NOT_NULL(cs);
    sourceName = ZrCore_String_Create(state, "literal_fact_test.zr", 20);
    ast = ZrParser_Parse(state, source, strlen(source), sourceName);
    expr = test_type_inference_first_expression(ast);

    TEST_ASSERT_NOT_NULL(expr);
    TEST_ASSERT_EQUAL_INT(ZR_AST_INTEGER_LITERAL, expr->type);

    ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
    TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
    expressionFact = ZrParser_SemanticFacts_FindExpressionByNode(cs->semanticContext, expr);
    numericFact = ZrParser_SemanticFacts_FindNumericByNode(cs->semanticContext, expr);

    TEST_ASSERT_NOT_NULL(expressionFact);
    TEST_ASSERT_EQUAL_INT(ZR_SEMANTIC_EXPRESSION_FACT_LITERAL, expressionFact->kind);
    TEST_ASSERT_EQUAL_INT(ZR_SEMANTIC_FACT_EXACT, expressionFact->exactness);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, expressionFact->inferredType.baseType);
    TEST_ASSERT_TRUE(expressionFact->hasConstant);
    TEST_ASSERT_EQUAL_INT64(42, expressionFact->constantValue.int64Value);
    TEST_ASSERT_NOT_NULL(numericFact);
    TEST_ASSERT_EQUAL_INT(ZR_SEMANTIC_NUMERIC_FACT_LITERAL, numericFact->kind);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, numericFact->targetType);
    TEST_ASSERT_FALSE(numericFact->mayOverflow);

    ZrParser_InferredType_Free(state, &result);
    ZrParser_Ast_Free(state, ast);
    destroy_test_compiler_state(cs);
    destroy_test_state(state);
}

static void test_type_inference_records_binary_expression_and_numeric_facts(void) {
    SZrState *state = create_test_state();
    SZrCompilerState *cs = ZR_NULL;
    SZrString *sourceName = ZR_NULL;
    SZrAstNode *ast = ZR_NULL;
    SZrAstNode *expr = ZR_NULL;
    SZrInferredType result;
    const SZrSemanticExpressionFact *expressionFact;
    const SZrSemanticNumericFact *numericFact;
    const char *source = "1 + 2;";

    TEST_ASSERT_NOT_NULL(state);
    cs = create_test_compiler_state(state);
    TEST_ASSERT_NOT_NULL(cs);
    sourceName = ZrCore_String_Create(state, "binary_fact_test.zr", 19);
    ast = ZrParser_Parse(state, source, strlen(source), sourceName);
    expr = test_type_inference_first_expression(ast);

    TEST_ASSERT_NOT_NULL(expr);
    TEST_ASSERT_EQUAL_INT(ZR_AST_BINARY_EXPRESSION, expr->type);

    ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
    TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
    expressionFact = ZrParser_SemanticFacts_FindExpressionByNode(cs->semanticContext, expr);
    numericFact = ZrParser_SemanticFacts_FindNumericByNode(cs->semanticContext, expr);

    TEST_ASSERT_NOT_NULL(expressionFact);
    TEST_ASSERT_EQUAL_INT(ZR_SEMANTIC_EXPRESSION_FACT_BINARY, expressionFact->kind);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, expressionFact->inferredType.baseType);
    TEST_ASSERT_NOT_NULL(numericFact);
    TEST_ASSERT_EQUAL_INT(ZR_SEMANTIC_NUMERIC_FACT_PROMOTION, numericFact->kind);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, numericFact->targetType);

    ZrParser_InferredType_Free(state, &result);
    ZrParser_Ast_Free(state, ast);
    destroy_test_compiler_state(cs);
    destroy_test_state(state);
}

static void test_compiler_state_initializes_semantic_context(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Compiler State - Initializes Semantic Context";

    TEST_START(testSummary);
    timer.startTime = clock();

    SZrState *state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    SZrCompilerState *cs = create_test_compiler_state(state);
    TEST_ASSERT_NOT_NULL(cs);

    TEST_INFO("Compiler state semantic bootstrap",
              "Testing that compiler state creates semantic context and shares it with type environment");

    TEST_ASSERT_TRUE(cs->semanticContext != ZR_NULL);
    TEST_ASSERT_TRUE(cs->typeEnv != ZR_NULL);
    TEST_ASSERT_TRUE(cs->semanticContext == cs->typeEnv->semanticContext);
    TEST_ASSERT_TRUE(cs->hirModule == ZR_NULL);

    destroy_test_compiler_state(cs);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_environment_registers_semantic_records(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Environment - Registers Semantic Records";
    SZrInferredType intType;
    SZrInferredType returnType;
    SZrArray paramTypes;
    const SZrSemanticSymbolRecord *varRecord;
    const SZrSemanticSymbolRecord *funcRecord;
    const SZrSemanticSymbolRecord *typeRecord;

    TEST_START(testSummary);
    timer.startTime = clock();

    SZrState *state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    SZrCompilerState *cs = create_test_compiler_state(state);
    TEST_ASSERT_NOT_NULL(cs);
    TEST_ASSERT_NOT_NULL(cs->semanticContext);

    TEST_INFO("Type environment semantic emission",
              "Testing variable/function/type registration writes semantic type, symbol and overload records");

    ZrParser_InferredType_Init(state, &intType, ZR_VALUE_TYPE_INT64);
    ZrParser_InferredType_Init(state, &returnType, ZR_VALUE_TYPE_INT64);
    ZrCore_Array_Construct(&paramTypes);

    TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterVariable(
        state, cs->typeEnv, ZrCore_String_Create(state, "value", 5), &intType));
    TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterFunction(
        state, cs->typeEnv, ZrCore_String_Create(state, "add", 3), &returnType, &paramTypes));
    TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterType(
        state, cs->typeEnv, ZrCore_String_Create(state, "Point", 5)));

    TEST_ASSERT_TRUE(cs->semanticContext->types.length > 0);
    TEST_ASSERT_TRUE(cs->semanticContext->symbols.length > 0);
    TEST_ASSERT_TRUE(cs->semanticContext->overloadSets.length > 0);

    varRecord = find_semantic_symbol_record(cs->semanticContext, "value", ZR_SEMANTIC_SYMBOL_KIND_VARIABLE);
    funcRecord = find_semantic_symbol_record(cs->semanticContext, "add", ZR_SEMANTIC_SYMBOL_KIND_FUNCTION);
    typeRecord = find_semantic_symbol_record(cs->semanticContext, "Point", ZR_SEMANTIC_SYMBOL_KIND_TYPE);

    TEST_ASSERT_NOT_NULL(varRecord);
    TEST_ASSERT_NOT_NULL(funcRecord);
    TEST_ASSERT_NOT_NULL(typeRecord);
    TEST_ASSERT_NOT_EQUAL(0, funcRecord->overloadSetId);
    TEST_ASSERT_NOT_EQUAL(0, varRecord->typeId);
    TEST_ASSERT_NOT_EQUAL(0, funcRecord->typeId);
    TEST_ASSERT_NOT_EQUAL(0, typeRecord->typeId);

    ZrParser_InferredType_Free(state, &returnType);
    ZrParser_InferredType_Free(state, &intType);
    destroy_test_compiler_state(cs);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_environment_registers_function_overloads(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Environment - Registers Function Overloads";
    SZrInferredType intType;
    SZrInferredType boolType;
    SZrInferredType doubleType;
    SZrArray intParams;
    SZrArray doubleParams;
    const SZrSemanticOverloadSetRecord *overloadRecord;

    TEST_START(testSummary);
    timer.startTime = clock();

    SZrState *state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    SZrCompilerState *cs = create_test_compiler_state(state);
    TEST_ASSERT_NOT_NULL(cs);
    TEST_ASSERT_NOT_NULL(cs->semanticContext);

    TEST_INFO("Function overload registration",
              "Testing that same-name functions with different signatures are retained in the type environment");

    ZrParser_InferredType_Init(state, &intType, ZR_VALUE_TYPE_INT64);
    ZrParser_InferredType_Init(state, &boolType, ZR_VALUE_TYPE_BOOL);
    ZrParser_InferredType_Init(state, &doubleType, ZR_VALUE_TYPE_DOUBLE);
    ZrCore_Array_Init(state, &intParams, sizeof(SZrInferredType), 1);
    ZrCore_Array_Init(state, &doubleParams, sizeof(SZrInferredType), 1);
    ZrCore_Array_Push(state, &intParams, &intType);
    ZrCore_Array_Push(state, &doubleParams, &doubleType);

    TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterFunction(
        state, cs->typeEnv, ZrCore_String_Create(state, "pick", 4), &intType, &intParams));
    TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterFunction(
        state, cs->typeEnv, ZrCore_String_Create(state, "pick", 4), &boolType, &doubleParams));
    TEST_ASSERT_EQUAL_UINT32(2, (TZrUInt32)cs->typeEnv->functionReturnTypes.length);

    overloadRecord = find_semantic_overload_set_record(cs->semanticContext, "pick");
    TEST_ASSERT_NOT_NULL(overloadRecord);
    TEST_ASSERT_EQUAL_UINT32(2, (TZrUInt32)overloadRecord->members.length);

    ZrCore_Array_Free(state, &doubleParams);
    ZrCore_Array_Free(state, &intParams);
    ZrParser_InferredType_Free(state, &doubleType);
    ZrParser_InferredType_Free(state, &boolType);
    ZrParser_InferredType_Free(state, &intType);
    destroy_test_compiler_state(cs);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_resolves_best_function_overload(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Resolves Best Function Overload";
    SZrInferredType intType;
    SZrInferredType boolType;
    SZrInferredType doubleType;
    SZrInferredType result;
    SZrArray intParams;
    SZrArray doubleParams;

    TEST_START(testSummary);
    timer.startTime = clock();

    SZrState *state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    SZrCompilerState *cs = create_test_compiler_state(state);
    TEST_ASSERT_NOT_NULL(cs);

    TEST_INFO("Function overload resolution",
              "Testing that function-call inference resolves to the uniquely best overload instead of first-name lookup");

    ZrParser_InferredType_Init(state, &intType, ZR_VALUE_TYPE_INT64);
    ZrParser_InferredType_Init(state, &boolType, ZR_VALUE_TYPE_BOOL);
    ZrParser_InferredType_Init(state, &doubleType, ZR_VALUE_TYPE_DOUBLE);
    ZrCore_Array_Init(state, &intParams, sizeof(SZrInferredType), 1);
    ZrCore_Array_Init(state, &doubleParams, sizeof(SZrInferredType), 1);
    ZrCore_Array_Push(state, &intParams, &intType);
    ZrCore_Array_Push(state, &doubleParams, &doubleType);

    TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterVariable(
        state, cs->typeEnv, ZrCore_String_Create(state, "value", 5), &doubleType));
    TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterFunction(
        state, cs->typeEnv, ZrCore_String_Create(state, "pick", 4), &intType, &intParams));
    TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterFunction(
        state, cs->typeEnv, ZrCore_String_Create(state, "pick", 4), &boolType, &doubleParams));

    {
        const char *source = "var result = pick(value);";
        SZrString *sourceName = ZrCore_String_Create(state, "test.zr", 7);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;

        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_TRUE(ast->data.script.statements->count > 0);

        {
            SZrAstNode *stmt = ast->data.script.statements->nodes[0];
            TEST_ASSERT_NOT_NULL(stmt);
            TEST_ASSERT_EQUAL_INT(ZR_AST_VARIABLE_DECLARATION, stmt->type);
            expr = stmt->data.variableDeclaration.value;
        }

        TEST_ASSERT_NOT_NULL(expr);
        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_BOOL, result.baseType);
        ZrParser_InferredType_Free(state, &result);
        ZrParser_Ast_Free(state, ast);
    }

    ZrCore_Array_Free(state, &doubleParams);
    ZrCore_Array_Free(state, &intParams);
    ZrParser_InferredType_Free(state, &doubleType);
    ZrParser_InferredType_Free(state, &boolType);
    ZrParser_InferredType_Free(state, &intType);
    destroy_test_compiler_state(cs);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_convert_ast_type_registers_generic_instance_semantics(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Registers Generic Instance Semantics";
    const SZrSemanticTypeRecord *genericRecord;
    SZrInferredType convertedType;

    TEST_START(testSummary);
    timer.startTime = clock();

    SZrState *state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    SZrCompilerState *cs = create_test_compiler_state(state);
    TEST_ASSERT_NOT_NULL(cs);
    TEST_ASSERT_NOT_NULL(cs->semanticContext);

    TEST_INFO("Generic type conversion",
              "Testing that generic AST types produce canonical inferred types and semantic generic-instance records");

    TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterType(
        state, cs->typeEnv, ZrCore_String_Create(state, "Box", 3)));

    {
        const char *source = "fn makeBox(value: int): Box<int> { return value; }";
        SZrString *sourceName = ZrCore_String_Create(state, "test.zr", 7);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrFunctionDeclaration *funcDecl;
        SZrInferredType *genericArg;

        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_TRUE(ast->data.script.statements->count > 0);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements->nodes[0]);
        TEST_ASSERT_EQUAL_INT(ZR_AST_FUNCTION_DECLARATION, ast->data.script.statements->nodes[0]->type);

        funcDecl = &ast->data.script.statements->nodes[0]->data.functionDeclaration;
        TEST_ASSERT_NOT_NULL(funcDecl->returnType);

        ZrParser_InferredType_Init(state, &convertedType, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_AstTypeToInferredType_Convert(cs, funcDecl->returnType, &convertedType));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, convertedType.baseType);
        TEST_ASSERT_NOT_NULL(convertedType.typeName);
        TEST_ASSERT_EQUAL_STRING("Box<int>", ZrCore_String_GetNativeString(convertedType.typeName));
        TEST_ASSERT_EQUAL_UINT32(1, (TZrUInt32)convertedType.elementTypes.length);

        genericArg = (SZrInferredType *)ZrCore_Array_Get(&convertedType.elementTypes, 0);
        TEST_ASSERT_NOT_NULL(genericArg);
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, genericArg->baseType);

        genericRecord = find_semantic_type_record(cs->semanticContext,
                                               "Box<int>",
                                               ZR_SEMANTIC_TYPE_KIND_GENERIC_INSTANCE);
        TEST_ASSERT_NOT_NULL(genericRecord);
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, genericRecord->baseType);

        ZrParser_InferredType_Free(state, &convertedType);
        ZrParser_Ast_Free(state, ast);
    }

    destroy_test_compiler_state(cs);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_convert_ast_type_preserves_ownership_qualifier(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Preserves Ownership Qualifier";
    const SZrSemanticTypeRecord *ownedRecord;
    SZrInferredType convertedType;

    TEST_START(testSummary);
    timer.startTime = clock();

    SZrState *state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    SZrCompilerState *cs = create_test_compiler_state(state);
    TEST_ASSERT_NOT_NULL(cs);
    TEST_ASSERT_NOT_NULL(cs->semanticContext);

    TEST_INFO("Ownership-qualified type conversion",
              "Testing that Unique<T>, Shared<T>, and Weak<T> survive AST-to-inferred-type conversion and semantic registration");

    TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterType(
        state, cs->typeEnv, ZrCore_String_Create(state, "Resource", 8)));
    TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterType(
        state, cs->typeEnv, ZrCore_String_Create(state, "Box", 3)));

    {
        const char *source =
            "var owned: Unique<Resource>;"
            "var sharedRef: Shared<Box<int>>;"
            "var weakRef: Weak<Resource>;";
        SZrString *sourceName = ZrCore_String_Create(state, "ownership_types_test.zr", 23);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *ownedDecl;
        SZrAstNode *sharedDecl;
        SZrAstNode *borrowedDecl;

        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_TRUE(ast->data.script.statements->count >= 3);

        ownedDecl = ast->data.script.statements->nodes[0];
        sharedDecl = ast->data.script.statements->nodes[1];
        borrowedDecl = ast->data.script.statements->nodes[2];
        TEST_ASSERT_NOT_NULL(ownedDecl);
        TEST_ASSERT_NOT_NULL(sharedDecl);
        TEST_ASSERT_NOT_NULL(borrowedDecl);
        TEST_ASSERT_EQUAL_INT(ZR_AST_VARIABLE_DECLARATION, ownedDecl->type);
        TEST_ASSERT_EQUAL_INT(ZR_AST_VARIABLE_DECLARATION, sharedDecl->type);
        TEST_ASSERT_EQUAL_INT(ZR_AST_VARIABLE_DECLARATION, borrowedDecl->type);
        TEST_ASSERT_NOT_NULL(ownedDecl->data.variableDeclaration.typeInfo);
        TEST_ASSERT_NOT_NULL(sharedDecl->data.variableDeclaration.typeInfo);
        TEST_ASSERT_NOT_NULL(borrowedDecl->data.variableDeclaration.typeInfo);

        ZrParser_InferredType_Init(state, &convertedType, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_AstTypeToInferredType_Convert(
            cs, ownedDecl->data.variableDeclaration.typeInfo, &convertedType));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, convertedType.baseType);
        TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_QUALIFIER_UNIQUE,
                              convertedType.ownershipQualifier);
        TEST_ASSERT_NOT_NULL(convertedType.typeName);
        TEST_ASSERT_EQUAL_STRING("Resource", ZrCore_String_GetNativeString(convertedType.typeName));
        ZrParser_InferredType_Free(state, &convertedType);

        ZrParser_InferredType_Init(state, &convertedType, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_AstTypeToInferredType_Convert(
            cs, sharedDecl->data.variableDeclaration.typeInfo, &convertedType));
        TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_QUALIFIER_SHARED,
                              convertedType.ownershipQualifier);
        TEST_ASSERT_NOT_NULL(convertedType.typeName);
        TEST_ASSERT_EQUAL_STRING("Box<int>", ZrCore_String_GetNativeString(convertedType.typeName));
        TEST_ASSERT_EQUAL_UINT32(1, (TZrUInt32)convertedType.elementTypes.length);
        ZrParser_InferredType_Free(state, &convertedType);

        ownedRecord = find_semantic_type_record(cs->semanticContext,
                                             "Resource",
                                             ZR_SEMANTIC_TYPE_KIND_REFERENCE);
        TEST_ASSERT_NOT_NULL(ownedRecord);
        TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_QUALIFIER_UNIQUE,
                              ownedRecord->ownershipQualifier);

        ZrParser_InferredType_Free(state, &convertedType);
        ZrParser_Ast_Free(state, ast);
    }

    destroy_test_compiler_state(cs);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_intrinsic_ownership_generic_types_convert_to_owner_qualifiers(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Intrinsic Ownership Generic Types";
    const char *source =
        "var owned: Unique<Resource>;"
        "var sharedRef: Shared<Box<int>>;"
        "var weakRef: Weak<Resource>;";
    const struct {
        TZrSize statementIndex;
        EZrOwnershipQualifier qualifier;
        const char *typeName;
        TZrUInt32 elementTypeCount;
    } cases[] = {
        {0, ZR_OWNERSHIP_QUALIFIER_UNIQUE, "Resource", 0},
        {1, ZR_OWNERSHIP_QUALIFIER_SHARED, "Box<int>", 1},
        {2, ZR_OWNERSHIP_QUALIFIER_WEAK, "Resource", 0},
    };

    TEST_START(testSummary);
    timer.startTime = clock();

    SZrState *state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    SZrCompilerState *cs = create_test_compiler_state(state);
    TEST_ASSERT_NOT_NULL(cs);

    TEST_INFO("Intrinsic ownership generic type conversion",
               "Testing that Unique<T>, Shared<T>, and Weak<T> are compiler intrinsic wrappers, not ordinary user-defined generic types");

    TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterType(
        state, cs->typeEnv, ZrCore_String_Create(state, "Resource", 8)));
    TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterType(
        state, cs->typeEnv, ZrCore_String_Create(state, "Box", 3)));

    {
        SZrString *sourceName = ZrCore_String_Create(state, "ownership_generic_types_test.zr", 31);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_UINT32(3, (TZrUInt32)ast->data.script.statements->count);

        for (TZrSize index = 0; index < ZR_ARRAY_COUNT(cases); index++) {
            SZrAstNode *decl = ast->data.script.statements->nodes[cases[index].statementIndex];
            SZrInferredType convertedType;

            TEST_ASSERT_NOT_NULL(decl);
            TEST_ASSERT_EQUAL_INT(ZR_AST_VARIABLE_DECLARATION, decl->type);
            TEST_ASSERT_NOT_NULL(decl->data.variableDeclaration.typeInfo);

            ZrParser_InferredType_Init(state, &convertedType, ZR_VALUE_TYPE_OBJECT);
            TEST_ASSERT_TRUE(ZrParser_AstTypeToInferredType_Convert(
                cs, decl->data.variableDeclaration.typeInfo, &convertedType));
            TEST_ASSERT_EQUAL_INT(cases[index].qualifier, convertedType.ownershipQualifier);
            TEST_ASSERT_NOT_NULL(convertedType.typeName);
            TEST_ASSERT_EQUAL_STRING(cases[index].typeName,
                                     ZrCore_String_GetNativeString(convertedType.typeName));
            TEST_ASSERT_EQUAL_UINT32(cases[index].elementTypeCount,
                                     (TZrUInt32)convertedType.elementTypes.length);
            ZrParser_InferredType_Free(state, &convertedType);
        }

        ZrParser_Ast_Free(state, ast);
    }

    destroy_test_compiler_state(cs);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_intrinsic_share_preserves_ownership_qualifier(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Construct Expression Preserves Ownership Qualifier";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "var owner = own Holder();"
                "share(owner);";
        SZrString *sourceName = ZrCore_String_Create(state, "construct_ownership_type_test.zr", 31);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *uniqueExpr = ZR_NULL;
        SZrAstNode *sharedExpr = ZR_NULL;
        SZrInferredType result;
        SZrTypePrototypeInfo holderInfo;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        init_test_type_prototype(state, &holderInfo, "Holder", ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
        holderInfo.modifierFlags |= ZR_DECLARATION_MODIFIER_RESOURCE;
        register_test_type_prototype(state, cs, &holderInfo);

        uniqueExpr = ast->data.script.statements->nodes[0]->data.variableDeclaration.value;
        sharedExpr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(uniqueExpr);
        TEST_ASSERT_NOT_NULL(sharedExpr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, uniqueExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_QUALIFIER_UNIQUE, result.ownershipQualifier);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Holder", ZrCore_String_GetNativeString(result.typeName));
        ZrParser_InferredType_Free(state, &result);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, sharedExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_QUALIFIER_SHARED, result.ownershipQualifier);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Holder", ZrCore_String_GetNativeString(result.typeName));
        ZrParser_InferredType_Free(state, &result);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_convert_ast_type_preserves_qualified_root_module_member_name(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Preserves Qualified Root Module Member Name";
    SZrInferredType convertedType;

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        SZrString *declarationAlias = ZrCore_String_CreateFromNative(state, "declaration");
        const SZrParserCompileToolModuleDescriptor *declarationProvider =
                ZrParser_CompileTool_FindModule("zr.compile.declaration");
        const char *source = "var patch: declaration.Patch = null;";
        SZrString *sourceName = ZrCore_String_Create(state, "qualified_root_module_member_type_test.zr", 42);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *decl;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(declarationProvider);
        TEST_ASSERT_TRUE(ZrParser_CompileToolBinding_DeclareProvider(
                cs, declarationAlias, declarationProvider));
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(1, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        decl = ast->data.script.statements->nodes[0];
        TEST_ASSERT_NOT_NULL(decl);
        TEST_ASSERT_EQUAL_INT(ZR_AST_VARIABLE_DECLARATION, decl->type);
        TEST_ASSERT_NOT_NULL(decl->data.variableDeclaration.typeInfo);

        ZrParser_InferredType_Init(state, &convertedType, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(
                ZrParser_AstTypeToInferredType_Convert(cs, decl->data.variableDeclaration.typeInfo, &convertedType));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, convertedType.baseType);
        TEST_ASSERT_NOT_NULL(convertedType.typeName);
        TEST_ASSERT_EQUAL_STRING("zr.compile.declaration.Patch", ZrCore_String_GetNativeString(convertedType.typeName));

        ZrParser_InferredType_Free(state, &convertedType);
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void expect_ownership_intrinsic_type_inference_failure(const char *source,
                                                              const char *sourceNameText,
                                                              const char *expectedMessage) {
    SZrState *state = create_test_state();
    SZrCompilerState *cs = create_test_compiler_state(state);
    SZrString *sourceName = ZR_NULL;
    SZrAstNode *ast = ZR_NULL;
    SZrTypePrototypeInfo holderInfo;
    SZrAstNode *exprStatement = ZR_NULL;
    SZrAstNode *expr = ZR_NULL;
    SZrInferredType result;
    TZrSize index;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(cs);
    TEST_ASSERT_NOT_NULL(source);
    TEST_ASSERT_NOT_NULL(sourceNameText);
    TEST_ASSERT_NOT_NULL(expectedMessage);

    sourceName = ZrCore_String_Create(state, (TZrNativeString)sourceNameText, strlen(sourceNameText));
    TEST_ASSERT_NOT_NULL(sourceName);
    ast = ZrParser_Parse(state, source, strlen(source), sourceName);
    TEST_ASSERT_NOT_NULL(ast);
    TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
    TEST_ASSERT_NOT_NULL(ast->data.script.statements);
    TEST_ASSERT_TRUE(ast->data.script.statements->count >= 1);

    init_test_type_prototype(state, &holderInfo, "Holder", ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    holderInfo.modifierFlags |= ZR_DECLARATION_MODIFIER_RESOURCE;
    register_test_type_prototype(state, cs, &holderInfo);

    cs->currentFunction = ZrCore_Function_New(state);
    TEST_ASSERT_NOT_NULL(cs->currentFunction);

    for (index = 0; index + 1 < ast->data.script.statements->count; index++) {
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[index]);
        TEST_ASSERT_FALSE(cs->hasError);
    }

    exprStatement = ast->data.script.statements->nodes[ast->data.script.statements->count - 1];
    TEST_ASSERT_NOT_NULL(exprStatement);
    TEST_ASSERT_EQUAL_INT(ZR_AST_EXPRESSION_STATEMENT, exprStatement->type);
    expr = exprStatement->data.expressionStatement.expr;
    TEST_ASSERT_NOT_NULL(expr);

    cs->hasError = ZR_FALSE;
    cs->errorMessage = ZR_NULL;
    ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
    TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, expr, &result));
    TEST_ASSERT_TRUE(cs->hasError);
    TEST_ASSERT_NOT_NULL(cs->errorMessage);
    TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, expectedMessage));
    ZrParser_InferredType_Free(state, &result);

    ZrCore_Function_Free(state, cs->currentFunction);
    cs->currentFunction = ZR_NULL;
    ZrParser_Ast_Free(state, ast);
    destroy_test_compiler_state(cs);
    destroy_test_state(state);
}

static void test_ownership_intrinsic_type_inference_rejects_invalid_operands(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Ownership Intrinsics Reject Invalid Operands";

    TEST_START(testSummary);
    timer.startTime = clock();
    TEST_INFO("Ownership intrinsic operand typing",
              "Testing that invalid current ownership operations are rejected during type inference");

    expect_ownership_intrinsic_type_inference_failure(
            "var owner = own Holder();"
            "degrade(owner);",
            "ownership_invalid_weak_unique_test.zr",
            "degrade(shared) requires a Shared owner");

    expect_ownership_intrinsic_type_inference_failure(
            "var seed = own Holder();"
            "var owner = share(seed);"
            "wake(owner);",
            "ownership_invalid_wake_shared_test.zr",
            "wake(weak) requires a Weak owner");

    expect_ownership_intrinsic_type_inference_failure(
            "drop(1);",
            "ownership_invalid_drop_plain_value_test.zr",
            "drop(owner) requires a Unique, Shared, or Weak owner");

    expect_ownership_intrinsic_type_inference_failure(
            "var seed = own Holder();"
            "var owner = share(seed);"
            "share(owner);",
            "ownership_invalid_share_shared_test.zr",
            "share(owner) requires a Unique owner");

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_unique_instance_only_calls_borrowed_methods(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Unique Instance Only Calls Borrowed Methods";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "var holder = own Holder();"
                "holder.peek();"
                "holder.take();";
        SZrString *sourceName = ZrCore_String_Create(state, "unique_borrowed_method_test.zr", 30);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *borrowedCallExpr = ZR_NULL;
        SZrAstNode *uniqueCallExpr = ZR_NULL;
        SZrInferredType result;
        SZrTypePrototypeInfo holderInfo;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(3, (int)ast->data.script.statements->count);

        init_test_type_prototype(state, &holderInfo, "Holder", ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
        holderInfo.modifierFlags |= ZR_DECLARATION_MODIFIER_RESOURCE;
        add_test_method_member(state, &holderInfo, "peek", "int", ZR_OWNERSHIP_QUALIFIER_BORROWED);
        add_test_method_member(state, &holderInfo, "take", "int", ZR_OWNERSHIP_QUALIFIER_UNIQUE);
        register_test_type_prototype(state, cs, &holderInfo);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        borrowedCallExpr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        uniqueCallExpr = ast->data.script.statements->nodes[2]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(borrowedCallExpr);
        TEST_ASSERT_NOT_NULL(uniqueCallExpr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, borrowedCallExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);
        ZrParser_InferredType_Free(state, &result);

        cs->hasError = ZR_FALSE;
        cs->errorMessage = ZR_NULL;
        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, uniqueCallExpr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage,
                                    "Unique-owned receivers can only call readonly-reference methods through this path"));
        ZrParser_InferredType_Free(state, &result);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_unique_value_is_compatible_with_borrowed_parameter(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Unique Value Is Compatible With Borrowed Parameter";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "var holder = own Holder();"
                "return Observe(holder);";
        SZrString *sourceName = ZrCore_String_Create(state, "borrowed_param_compat_test.zr", 29);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;
        SZrTypePrototypeInfo holderInfo;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        init_test_type_prototype(state, &holderInfo, "Holder", ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
        holderInfo.modifierFlags |= ZR_DECLARATION_MODIFIER_RESOURCE;
        register_test_type_prototype(state, cs, &holderInfo);
        register_test_function_with_one_param(state,
                                              cs,
                                              "Observe",
                                              ZR_VALUE_TYPE_INT64,
                                              ZR_NULL,
                                              ZR_VALUE_TYPE_OBJECT,
                                              "Holder",
                                              ZR_OWNERSHIP_QUALIFIER_BORROWED);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.returnStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);
        TEST_ASSERT_FALSE(cs->hasError);
        ZrParser_InferredType_Free(state, &result);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_weak_value_requires_wake_before_borrowed_parameter(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Weak Value Requires Wake Before Borrowed Parameter";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "var seed = own Holder();"
                "var owner = share(seed);"
                "var watcher = degrade(owner);"
                "return Observe(watcher);";
        const char *sourceNameText = "weak_requires_wake_param_test.zr";
        SZrString *sourceName = ZrCore_String_Create(
                state, (TZrNativeString)sourceNameText, strlen(sourceNameText));
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;
        SZrTypePrototypeInfo holderInfo;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(4, (int)ast->data.script.statements->count);

        init_test_type_prototype(state, &holderInfo, "Holder", ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
        holderInfo.modifierFlags |= ZR_DECLARATION_MODIFIER_RESOURCE;
        register_test_type_prototype(state, cs, &holderInfo);
        register_test_function_with_one_param(state,
                                              cs,
                                              "Observe",
                                              ZR_VALUE_TYPE_INT64,
                                              ZR_NULL,
                                              ZR_VALUE_TYPE_OBJECT,
                                              "Holder",
                                              ZR_OWNERSHIP_QUALIFIER_BORROWED);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[2]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[3]->data.returnStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        cs->hasError = ZR_FALSE;
        cs->errorMessage = ZR_NULL;
        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(
                cs->errorMessage,
                "Weak value must be woken before it can be borrowed"));
        ZrParser_InferredType_Free(state, &result);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_weak_receiver_direct_access_infers_guarded_target_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Weak Direct Receiver Uses Guarded Target Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "var seed = own Holder();"
                "var owner = share(seed);"
                "var watcher = degrade(owner);"
                "watcher.peek();";
        const char *sourceNameText = "weak_direct_guarded_method_test.zr";
        SZrString *sourceName = ZrCore_String_Create(
                state, (TZrNativeString)sourceNameText, strlen(sourceNameText));
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;
        SZrTypePrototypeInfo holderInfo;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(4, (int)ast->data.script.statements->count);

        init_test_type_prototype(state, &holderInfo, "Holder", ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
        holderInfo.modifierFlags |= ZR_DECLARATION_MODIFIER_RESOURCE;
        add_test_method_member(state, &holderInfo, "peek", "int", ZR_OWNERSHIP_QUALIFIER_BORROWED);
        register_test_type_prototype(state, cs, &holderInfo);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[2]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[3]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        cs->hasError = ZR_FALSE;
        cs->errorMessage = ZR_NULL;
        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_FALSE(cs->hasError);
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);
        ZrParser_InferredType_Free(state, &result);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void expect_plain_parameter_rejects_ownership_argument(EZrOwnershipQualifier qualifier,
                                                              const char *expectedMessage,
                                                              const char *sourceNameText) {
    SZrState *state = create_test_state();
    SZrCompilerState *cs = create_test_compiler_state(state);
    const char *source = "return Observe(value);";
    SZrString *sourceName = ZrCore_String_Create(state, (TZrNativeString)sourceNameText, strlen(sourceNameText));
    SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
    SZrAstNode *expr = ZR_NULL;
    SZrString *valueName = ZR_NULL;
    SZrInferredType valueType;
    SZrInferredType result;
    SZrTypePrototypeInfo holderInfo;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(cs);
    TEST_ASSERT_NOT_NULL(ast);
    TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
    TEST_ASSERT_NOT_NULL(ast->data.script.statements);
    TEST_ASSERT_EQUAL_INT(1, (int)ast->data.script.statements->count);

    init_test_type_prototype(state, &holderInfo, "Holder", ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    register_test_type_prototype(state, cs, &holderInfo);
    register_test_function_with_one_param(state,
                                          cs,
                                          "Observe",
                                          ZR_VALUE_TYPE_INT64,
                                          ZR_NULL,
                                          ZR_VALUE_TYPE_OBJECT,
                                          "Holder",
                                          ZR_OWNERSHIP_QUALIFIER_NONE);

    valueName = ZrCore_String_Create(state, "value", 5);
    TEST_ASSERT_NOT_NULL(valueName);
    init_test_object_type(state, &valueType, "Holder", qualifier);
    TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterVariable(state, cs->typeEnv, valueName, &valueType));
    ZrParser_InferredType_Free(state, &valueType);

    expr = ast->data.script.statements->nodes[0]->data.returnStatement.expr;
    TEST_ASSERT_NOT_NULL(expr);

    cs->hasError = ZR_FALSE;
    cs->errorMessage = ZR_NULL;
    ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
    TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, expr, &result));
    TEST_ASSERT_TRUE(cs->hasError);
    TEST_ASSERT_NOT_NULL(cs->errorMessage);
    TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, expectedMessage));
    ZrParser_InferredType_Free(state, &result);

    ZrParser_Ast_Free(state, ast);
    destroy_test_compiler_state(cs);
    destroy_test_state(state);
}

static void test_borrowed_value_cannot_flow_to_plain_parameter(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Borrowed Value Cannot Flow To Plain Parameter";

    TEST_START(testSummary);
    timer.startTime = clock();

    expect_plain_parameter_rejects_ownership_argument(
            ZR_OWNERSHIP_QUALIFIER_BORROWED,
            "Borrowed value cannot escape its owner",
            "borrowed_escape_type_test.zr");

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_loaned_value_cannot_flow_to_plain_parameter(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Loaned Value Cannot Flow To Plain Parameter";

    TEST_START(testSummary);
    timer.startTime = clock();

    expect_plain_parameter_rejects_ownership_argument(
            ZR_OWNERSHIP_QUALIFIER_LOANED,
            "Loaned value cannot escape its owner",
            "loaned_escape_type_test.zr");

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_owned_value_rejects_implicit_plain_parameter_flow(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Owned Value Rejects Implicit Plain Parameter Flow";

    TEST_START(testSummary);
    timer.startTime = clock();

    expect_plain_parameter_rejects_ownership_argument(
            ZR_OWNERSHIP_QUALIFIER_UNIQUE,
            "Owned value cannot flow into a plain GC value implicitly",
            "unique_to_plain_param_test.zr");
    expect_plain_parameter_rejects_ownership_argument(
            ZR_OWNERSHIP_QUALIFIER_SHARED,
            "Owned value cannot flow into a plain GC value implicitly",
            "shared_to_plain_param_test.zr");

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void expect_assignment_expression_rejects_ownership_flow(const char *source,
                                                                EZrOwnershipQualifier qualifier,
                                                                const char *expectedMessage,
                                                                const char *sourceNameText,
                                                                TZrBool useFieldTarget) {
    SZrState *state = create_test_state();
    SZrCompilerState *cs = create_test_compiler_state(state);
    SZrString *sourceName = ZrCore_String_Create(state, (TZrNativeString)sourceNameText, strlen(sourceNameText));
    SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
    SZrAstNode *expr = ZR_NULL;
    SZrInferredType holderType;
    SZrInferredType boxType;
    SZrInferredType valueType;
    SZrInferredType result;
    SZrTypePrototypeInfo holderInfo;
    SZrTypePrototypeInfo boxInfo;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(cs);
    TEST_ASSERT_NOT_NULL(ast);
    TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
    TEST_ASSERT_NOT_NULL(ast->data.script.statements);
    TEST_ASSERT_EQUAL_INT(1, (int)ast->data.script.statements->count);

    init_test_type_prototype(state, &holderInfo, "Holder", ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
    register_test_type_prototype(state, cs, &holderInfo);

    if (useFieldTarget) {
        init_test_type_prototype(state, &boxInfo, "Box", ZR_OBJECT_PROTOTYPE_TYPE_CLASS);
        add_test_field_member(state, &boxInfo, "slot", "Holder", ZR_OWNERSHIP_QUALIFIER_NONE);
        register_test_type_prototype(state, cs, &boxInfo);

        init_test_object_type(state, &boxType, "Box", ZR_OWNERSHIP_QUALIFIER_NONE);
        TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterVariable(
                state, cs->typeEnv, ZrCore_String_Create(state, "box", 3), &boxType));
        ZrParser_InferredType_Free(state, &boxType);
    } else {
        init_test_object_type(state, &holderType, "Holder", ZR_OWNERSHIP_QUALIFIER_NONE);
        TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterVariable(
                state, cs->typeEnv, ZrCore_String_Create(state, "target", 6), &holderType));
        ZrParser_InferredType_Free(state, &holderType);
    }

    init_test_object_type(state, &valueType, "Holder", qualifier);
    TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterVariable(
            state, cs->typeEnv, ZrCore_String_Create(state, "value", 5), &valueType));
    ZrParser_InferredType_Free(state, &valueType);

    expr = ast->data.script.statements->nodes[0]->data.expressionStatement.expr;
    TEST_ASSERT_NOT_NULL(expr);
    TEST_ASSERT_EQUAL_INT(ZR_AST_ASSIGNMENT_EXPRESSION, expr->type);

    cs->hasError = ZR_FALSE;
    cs->errorMessage = ZR_NULL;
    ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
    TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, expr, &result));
    TEST_ASSERT_TRUE(cs->hasError);
    TEST_ASSERT_NOT_NULL(cs->errorMessage);
    TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, expectedMessage));
    ZrParser_InferredType_Free(state, &result);

    ZrParser_Ast_Free(state, ast);
    destroy_test_compiler_state(cs);
    destroy_test_state(state);
}

static void test_ownership_escape_diagnostics_apply_to_assignment_expressions(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Ownership Escape Diagnostics Apply To Assignment Expressions";

    TEST_START(testSummary);
    timer.startTime = clock();

    expect_assignment_expression_rejects_ownership_flow(
            "target = value;",
            ZR_OWNERSHIP_QUALIFIER_BORROWED,
            "Borrowed value cannot escape its owner",
            "borrowed_assignment_expression_test.zr",
            ZR_FALSE);
    expect_assignment_expression_rejects_ownership_flow(
            "target = value;",
            ZR_OWNERSHIP_QUALIFIER_LOANED,
            "Loaned value cannot escape its owner",
            "loaned_assignment_expression_test.zr",
            ZR_FALSE);
    expect_assignment_expression_rejects_ownership_flow(
            "target = value;",
            ZR_OWNERSHIP_QUALIFIER_UNIQUE,
            "Owned value cannot flow into a plain GC value implicitly",
            "unique_assignment_expression_test.zr",
            ZR_FALSE);
    expect_assignment_expression_rejects_ownership_flow(
            "target = value;",
            ZR_OWNERSHIP_QUALIFIER_SHARED,
            "Owned value cannot flow into a plain GC value implicitly",
            "shared_assignment_expression_test.zr",
            ZR_FALSE);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_ownership_escape_diagnostics_apply_to_field_assignment_expressions(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Ownership Escape Diagnostics Apply To Field Assignment Expressions";

    TEST_START(testSummary);
    timer.startTime = clock();

    expect_assignment_expression_rejects_ownership_flow(
            "box.slot = value;",
            ZR_OWNERSHIP_QUALIFIER_BORROWED,
            "Borrowed value cannot escape its owner",
            "borrowed_field_assignment_expression_test.zr",
            ZR_TRUE);
    expect_assignment_expression_rejects_ownership_flow(
            "box.slot = value;",
            ZR_OWNERSHIP_QUALIFIER_LOANED,
            "Loaned value cannot escape its owner",
            "loaned_field_assignment_expression_test.zr",
            ZR_TRUE);
    expect_assignment_expression_rejects_ownership_flow(
            "box.slot = value;",
            ZR_OWNERSHIP_QUALIFIER_UNIQUE,
            "Owned value cannot flow into a plain GC value implicitly",
            "unique_field_assignment_expression_test.zr",
            ZR_TRUE);
    expect_assignment_expression_rejects_ownership_flow(
            "box.slot = value;",
            ZR_OWNERSHIP_QUALIFIER_SHARED,
            "Owned value cannot flow into a plain GC value implicitly",
            "shared_field_assignment_expression_test.zr",
            ZR_TRUE);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_borrowed_and_loaned_values_cannot_escape_through_assignment(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Borrowed And Loaned Values Cannot Escape Through Assignment";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        SZrInferredType plainType;
        SZrInferredType uniqueType;
        SZrInferredType borrowedType;
        SZrInferredType loanedType;
        SZrFileRange location = {{0, 1, 1}, {0, 1, 8}, ZR_NULL};

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);

        init_test_object_type(state, &plainType, "Resource", ZR_OWNERSHIP_QUALIFIER_NONE);
        init_test_object_type(state, &uniqueType, "Resource", ZR_OWNERSHIP_QUALIFIER_UNIQUE);
        init_test_object_type(state, &borrowedType, "Resource", ZR_OWNERSHIP_QUALIFIER_BORROWED);
        init_test_object_type(state, &loanedType, "Resource", ZR_OWNERSHIP_QUALIFIER_LOANED);

        cs->hasError = ZR_FALSE;
        cs->errorMessage = ZR_NULL;
        TEST_ASSERT_FALSE(ZrParser_AssignmentCompatibility_Check(cs, &plainType, &borrowedType, location));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Borrowed value cannot escape its owner"));

        cs->hasError = ZR_FALSE;
        cs->errorMessage = ZR_NULL;
        TEST_ASSERT_FALSE(ZrParser_AssignmentCompatibility_Check(cs, &plainType, &loanedType, location));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Loaned value cannot escape its owner"));

        cs->hasError = ZR_FALSE;
        cs->errorMessage = ZR_NULL;
        TEST_ASSERT_FALSE(ZrParser_AssignmentCompatibility_Check(cs, &uniqueType, &loanedType, location));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Loaned value cannot escape its owner"));

        ZrParser_InferredType_Free(state, &plainType);
        ZrParser_InferredType_Free(state, &uniqueType);
        ZrParser_InferredType_Free(state, &borrowedType);
        ZrParser_InferredType_Free(state, &loanedType);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_borrowed_and_loaned_values_bind_to_compatible_references(void) {
    SZrTestTimer timer = {0};
    const char *testSummary =
            "Type Inference - Borrowed And Loaned Values Bind To Compatible References";
    SZrState *state = create_test_state();
    SZrCompilerState *cs = create_test_compiler_state(state);
    SZrInferredType readonlyReferenceType;
    SZrInferredType writableReferenceType;
    SZrInferredType borrowedType;
    SZrInferredType loanedType;
    SZrInferredType plainElementType;
    SZrInferredType uniqueElementType;
    SZrInferredType readonlyReferenceBoxType;
    SZrInferredType borrowedUniqueBoxType;
    SZrFileRange location = {{0, 1, 1}, {0, 1, 8}, ZR_NULL};

    TEST_START(testSummary);
    timer.startTime = clock();

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(cs);
    init_test_object_type(state,
                          &readonlyReferenceType,
                          "Resource",
                          ZR_OWNERSHIP_QUALIFIER_NONE);
    readonlyReferenceType.referenceAccess = ZR_REFERENCE_ACCESS_READONLY;
    init_test_object_type(state,
                          &writableReferenceType,
                          "Resource",
                          ZR_OWNERSHIP_QUALIFIER_NONE);
    writableReferenceType.referenceAccess = ZR_REFERENCE_ACCESS_WRITABLE;
    init_test_object_type(state,
                          &borrowedType,
                          "Resource",
                          ZR_OWNERSHIP_QUALIFIER_BORROWED);
    init_test_object_type(state,
                          &loanedType,
                          "Resource",
                          ZR_OWNERSHIP_QUALIFIER_LOANED);
    init_test_object_type(state,
                          &plainElementType,
                          "Resource",
                          ZR_OWNERSHIP_QUALIFIER_NONE);
    init_test_object_type(state,
                          &uniqueElementType,
                          "Resource",
                          ZR_OWNERSHIP_QUALIFIER_UNIQUE);
    init_test_generic_object_type(state,
                                  &readonlyReferenceBoxType,
                                  "Box<Resource>",
                                  &plainElementType,
                                  ZR_OWNERSHIP_QUALIFIER_NONE);
    readonlyReferenceBoxType.referenceAccess = ZR_REFERENCE_ACCESS_READONLY;
    init_test_generic_object_type(state,
                                  &borrowedUniqueBoxType,
                                  "Box<Resource>",
                                  &uniqueElementType,
                                  ZR_OWNERSHIP_QUALIFIER_BORROWED);

    TEST_ASSERT_TRUE(ZrParser_AssignmentCompatibility_Check(
            cs, &readonlyReferenceType, &borrowedType, location));
    TEST_ASSERT_FALSE(cs->hasError);
    TEST_ASSERT_TRUE(ZrParser_AssignmentCompatibility_Check(
            cs, &readonlyReferenceType, &loanedType, location));
    TEST_ASSERT_FALSE(cs->hasError);
    TEST_ASSERT_TRUE(ZrParser_AssignmentCompatibility_Check(
            cs, &writableReferenceType, &loanedType, location));
    TEST_ASSERT_FALSE(cs->hasError);

    TEST_ASSERT_FALSE(ZrParser_AssignmentCompatibility_Check(
            cs, &writableReferenceType, &borrowedType, location));
    TEST_ASSERT_TRUE(cs->hasError);
    TEST_ASSERT_NOT_NULL(cs->errorMessage);
    TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage,
                               "Borrowed value cannot escape its owner"));

    cs->hasError = ZR_FALSE;
    cs->errorMessage = ZR_NULL;
    TEST_ASSERT_FALSE(ZrParser_AssignmentCompatibility_Check(
            cs, &readonlyReferenceBoxType, &borrowedUniqueBoxType, location));
    TEST_ASSERT_TRUE(cs->hasError);
    TEST_ASSERT_NOT_NULL(cs->errorMessage);
    TEST_ASSERT_NOT_NULL(strstr(
            cs->errorMessage,
            "Owned value cannot flow into a plain GC value implicitly"));

    ZrParser_InferredType_Free(state, &readonlyReferenceType);
    ZrParser_InferredType_Free(state, &writableReferenceType);
    ZrParser_InferredType_Free(state, &borrowedType);
    ZrParser_InferredType_Free(state, &loanedType);
    ZrParser_InferredType_Free(state, &readonlyReferenceBoxType);
    ZrParser_InferredType_Free(state, &borrowedUniqueBoxType);
    ZrParser_InferredType_Free(state, &plainElementType);
    ZrParser_InferredType_Free(state, &uniqueElementType);
    destroy_test_compiler_state(cs);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_owned_value_rejects_implicit_plain_flow(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Owned Value Rejects Implicit Plain Flow";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        SZrInferredType plainType;
        SZrInferredType uniqueType;
        SZrInferredType sharedType;
        SZrFileRange location = {{0, 1, 1}, {0, 1, 8}, ZR_NULL};

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);

        init_test_object_type(state, &plainType, "Resource", ZR_OWNERSHIP_QUALIFIER_NONE);
        init_test_object_type(state, &uniqueType, "Resource", ZR_OWNERSHIP_QUALIFIER_UNIQUE);
        init_test_object_type(state, &sharedType, "Resource", ZR_OWNERSHIP_QUALIFIER_SHARED);

        cs->hasError = ZR_FALSE;
        cs->errorMessage = ZR_NULL;
        TEST_ASSERT_FALSE(ZrParser_AssignmentCompatibility_Check(cs, &plainType, &uniqueType, location));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Owned value cannot flow into a plain GC value implicitly"));

        cs->hasError = ZR_FALSE;
        cs->errorMessage = ZR_NULL;
        TEST_ASSERT_FALSE(ZrParser_AssignmentCompatibility_Check(cs, &plainType, &sharedType, location));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Owned value cannot flow into a plain GC value implicitly"));

        ZrParser_InferredType_Free(state, &plainType);
        ZrParser_InferredType_Free(state, &uniqueType);
        ZrParser_InferredType_Free(state, &sharedType);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_nested_ownership_generic_arguments_cannot_escape_through_assignment(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Nested Ownership Generic Arguments Cannot Escape Through Assignment";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        SZrInferredType plainResourceType;
        SZrInferredType borrowedResourceType;
        SZrInferredType loanedResourceType;
        SZrInferredType uniqueResourceType;
        SZrInferredType sharedResourceType;
        SZrInferredType plainBoxType;
        SZrInferredType borrowedBoxType;
        SZrInferredType loanedBoxType;
        SZrInferredType uniqueBoxType;
        SZrInferredType sharedBoxType;
        SZrFileRange location = {{0, 1, 1}, {0, 1, 8}, ZR_NULL};

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);

        init_test_object_type(state, &plainResourceType, "Resource", ZR_OWNERSHIP_QUALIFIER_NONE);
        init_test_object_type(state, &borrowedResourceType, "Resource", ZR_OWNERSHIP_QUALIFIER_BORROWED);
        init_test_object_type(state, &loanedResourceType, "Resource", ZR_OWNERSHIP_QUALIFIER_LOANED);
        init_test_object_type(state, &uniqueResourceType, "Resource", ZR_OWNERSHIP_QUALIFIER_UNIQUE);
        init_test_object_type(state, &sharedResourceType, "Resource", ZR_OWNERSHIP_QUALIFIER_SHARED);

        init_test_generic_object_type(state,
                                      &plainBoxType,
                                      "Box<Resource>",
                                      &plainResourceType,
                                      ZR_OWNERSHIP_QUALIFIER_NONE);
        init_test_generic_object_type(state,
                                      &borrowedBoxType,
                                      "Box<Resource>",
                                      &borrowedResourceType,
                                      ZR_OWNERSHIP_QUALIFIER_NONE);
        init_test_generic_object_type(state,
                                      &loanedBoxType,
                                      "Box<Resource>",
                                      &loanedResourceType,
                                      ZR_OWNERSHIP_QUALIFIER_NONE);
        init_test_generic_object_type(state,
                                      &uniqueBoxType,
                                      "Box<Resource>",
                                      &uniqueResourceType,
                                      ZR_OWNERSHIP_QUALIFIER_NONE);
        init_test_generic_object_type(state,
                                      &sharedBoxType,
                                      "Box<Resource>",
                                      &sharedResourceType,
                                      ZR_OWNERSHIP_QUALIFIER_NONE);

        cs->hasError = ZR_FALSE;
        cs->errorMessage = ZR_NULL;
        TEST_ASSERT_FALSE(ZrParser_AssignmentCompatibility_Check(cs, &plainBoxType, &borrowedBoxType, location));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Borrowed value cannot escape its owner"));

        cs->hasError = ZR_FALSE;
        cs->errorMessage = ZR_NULL;
        TEST_ASSERT_FALSE(ZrParser_AssignmentCompatibility_Check(cs, &plainBoxType, &loanedBoxType, location));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Loaned value cannot escape its owner"));

        cs->hasError = ZR_FALSE;
        cs->errorMessage = ZR_NULL;
        TEST_ASSERT_FALSE(ZrParser_AssignmentCompatibility_Check(cs, &plainBoxType, &uniqueBoxType, location));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Owned value cannot flow into a plain GC value implicitly"));

        cs->hasError = ZR_FALSE;
        cs->errorMessage = ZR_NULL;
        TEST_ASSERT_FALSE(ZrParser_AssignmentCompatibility_Check(cs, &plainBoxType, &sharedBoxType, location));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Owned value cannot flow into a plain GC value implicitly"));

        ZrParser_InferredType_Free(state, &plainBoxType);
        ZrParser_InferredType_Free(state, &borrowedBoxType);
        ZrParser_InferredType_Free(state, &loanedBoxType);
        ZrParser_InferredType_Free(state, &uniqueBoxType);
        ZrParser_InferredType_Free(state, &sharedBoxType);
        ZrParser_InferredType_Free(state, &plainResourceType);
        ZrParser_InferredType_Free(state, &borrowedResourceType);
        ZrParser_InferredType_Free(state, &loanedResourceType);
        ZrParser_InferredType_Free(state, &uniqueResourceType);
        ZrParser_InferredType_Free(state, &sharedResourceType);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

// 测试浮点数字面量类型推断
static void test_type_inference_float_literal(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Float Literal";

    TEST_START(testSummary);
    timer.startTime = clock();

    SZrState *state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    SZrCompilerState *cs = create_test_compiler_state(state);
    TEST_ASSERT_NOT_NULL(cs);

    TEST_INFO("Float literal type inference", "Testing type inference for float literal: 1.5");

    // 解析浮点数表达式
    const char *source = "1.5;";
    SZrString *sourceName = ZrCore_String_Create(state, "test.zr", 7);
    SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

    if (ast == ZR_NULL || ast->type != ZR_AST_SCRIPT) {
        TEST_FAIL_CUSTOM(timer, testSummary, "Failed to parse float literal");
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
        return;
    }

    // 获取表达式节点
    SZrAstNode *expr = ZR_NULL;
    if (ast->data.script.statements != ZR_NULL && ast->data.script.statements->count > 0) {
        SZrAstNode *stmt = ast->data.script.statements->nodes[0];
        if (stmt->type == ZR_AST_EXPRESSION_STATEMENT && stmt->data.expressionStatement.expr != ZR_NULL) {
            expr = stmt->data.expressionStatement.expr;
        }
    }

    if (expr == ZR_NULL || expr->type != ZR_AST_FLOAT_LITERAL) {
        TEST_FAIL_CUSTOM(timer, testSummary, "Failed to get float literal node");
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
        return;
    }

    // 推断类型
    SZrInferredType result;
    TZrBool success = ZrParser_LiteralType_Infer(cs, expr, &result);

    TEST_ASSERT_TRUE(success);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_DOUBLE, result.baseType);

    ZrParser_InferredType_Free(state, &result);
    ZrParser_Ast_Free(state, ast);
    destroy_test_compiler_state(cs);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

// 测试字符串字面量类型推断
static void test_type_inference_string_literal(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - String Literal";

    TEST_START(testSummary);
    timer.startTime = clock();

    SZrState *state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    SZrCompilerState *cs = create_test_compiler_state(state);
    TEST_ASSERT_NOT_NULL(cs);

    TEST_INFO("String literal type inference", "Testing type inference for string literal: \"hello\"");

    // 解析字符串表达式
    const char *source = "\"hello\";";
    SZrString *sourceName = ZrCore_String_Create(state, "test.zr", 7);
    SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

    if (ast == ZR_NULL || ast->type != ZR_AST_SCRIPT) {
        TEST_FAIL_CUSTOM(timer, testSummary, "Failed to parse string literal");
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
        return;
    }

    // 获取表达式节点
    SZrAstNode *expr = ZR_NULL;
    if (ast->data.script.statements != ZR_NULL && ast->data.script.statements->count > 0) {
        SZrAstNode *stmt = ast->data.script.statements->nodes[0];
        if (stmt->type == ZR_AST_EXPRESSION_STATEMENT && stmt->data.expressionStatement.expr != ZR_NULL) {
            expr = stmt->data.expressionStatement.expr;
        }
    }

    if (expr == ZR_NULL || expr->type != ZR_AST_STRING_LITERAL) {
        TEST_FAIL_CUSTOM(timer, testSummary, "Failed to get string literal node");
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
        return;
    }

    // 推断类型
    SZrInferredType result;
    TZrBool success = ZrParser_LiteralType_Infer(cs, expr, &result);

    TEST_ASSERT_TRUE(success);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_STRING, result.baseType);

    ZrParser_InferredType_Free(state, &result);
    ZrParser_Ast_Free(state, ast);
    destroy_test_compiler_state(cs);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

// 测试布尔字面量类型推断
static void test_type_inference_boolean_literal(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Boolean Literal";

    TEST_START(testSummary);
    timer.startTime = clock();

    SZrState *state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    SZrCompilerState *cs = create_test_compiler_state(state);
    TEST_ASSERT_NOT_NULL(cs);

    TEST_INFO("Boolean literal type inference", "Testing type inference for boolean literal: true");

    // 解析布尔表达式
    const char *source = "true;";
    SZrString *sourceName = ZrCore_String_Create(state, "test.zr", 7);
    SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

    if (ast == ZR_NULL || ast->type != ZR_AST_SCRIPT) {
        TEST_FAIL_CUSTOM(timer, testSummary, "Failed to parse boolean literal");
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
        return;
    }

    // 获取表达式节点
    SZrAstNode *expr = ZR_NULL;
    if (ast->data.script.statements != ZR_NULL && ast->data.script.statements->count > 0) {
        SZrAstNode *stmt = ast->data.script.statements->nodes[0];
        if (stmt->type == ZR_AST_EXPRESSION_STATEMENT && stmt->data.expressionStatement.expr != ZR_NULL) {
            expr = stmt->data.expressionStatement.expr;
        }
    }

    if (expr == ZR_NULL || expr->type != ZR_AST_BOOLEAN_LITERAL) {
        TEST_FAIL_CUSTOM(timer, testSummary, "Failed to get boolean literal node");
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
        return;
    }

    // 推断类型
    SZrInferredType result;
    TZrBool success = ZrParser_LiteralType_Infer(cs, expr, &result);

    TEST_ASSERT_TRUE(success);
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_BOOL, result.baseType);

    ZrParser_InferredType_Free(state, &result);
    ZrParser_Ast_Free(state, ast);
    destroy_test_compiler_state(cs);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

// 测试二元表达式类型推断
static void test_type_inference_binary_expression(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Binary Expression";

    TEST_START(testSummary);
    timer.startTime = clock();

    SZrState *state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    SZrCompilerState *cs = create_test_compiler_state(state);
    TEST_ASSERT_NOT_NULL(cs);

    TEST_INFO("Binary expression type inference", "Testing type inference for binary expression: 1 + 2");

    // 解析二元表达式
    const char *source = "1 + 2;";
    SZrString *sourceName = ZrCore_String_Create(state, "test.zr", 7);
    SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

    if (ast == ZR_NULL || ast->type != ZR_AST_SCRIPT) {
        TEST_FAIL_CUSTOM(timer, testSummary, "Failed to parse binary expression");
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
        return;
    }

    // 获取表达式节点
    SZrAstNode *expr = ZR_NULL;
    if (ast->data.script.statements != ZR_NULL && ast->data.script.statements->count > 0) {
        SZrAstNode *stmt = ast->data.script.statements->nodes[0];
        if (stmt->type == ZR_AST_EXPRESSION_STATEMENT && stmt->data.expressionStatement.expr != ZR_NULL) {
            expr = stmt->data.expressionStatement.expr;
        }
    }

    if (expr == ZR_NULL || expr->type != ZR_AST_BINARY_EXPRESSION) {
        TEST_FAIL_CUSTOM(timer, testSummary, "Failed to get binary expression node");
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
        return;
    }

    // 推断类型
    SZrInferredType result;
    TZrBool success = ZrParser_BinaryExpressionType_Infer(cs, expr, &result);

    TEST_ASSERT_TRUE(success);
    // 整数相加应该返回整数类型
    TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);

    ZrParser_InferredType_Free(state, &result);
    ZrParser_Ast_Free(state, ast);
    destroy_test_compiler_state(cs);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_parser_supports_ownership_types_and_template_strings(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Parser - Ownership Types And Template Strings";

    TEST_START(testSummary);
    timer.startTime = clock();

    SZrState *state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    TEST_INFO("Ownership-qualified type parsing and template string parsing",
              "Testing Unique/Shared/Weak type annotations and backtick template strings with interpolation");

    const char *source =
        "var owned: Unique<Resource>;"
        "var sharedRef: Shared<Box<int>>;"
        "var weakRef: Weak<Resource>;"
        "var message = `hello ${1}`;";
    SZrString *sourceName = ZrCore_String_Create(state, "ownership_template_test.zr", 26);
    SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

    TEST_ASSERT_NOT_NULL(ast);
    TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
    TEST_ASSERT_NOT_NULL(ast->data.script.statements);
    TEST_ASSERT_TRUE(ast->data.script.statements->count >= 4);

    {
        SZrAstNode *ownedDecl = ast->data.script.statements->nodes[0];
        SZrAstNode *sharedDecl = ast->data.script.statements->nodes[1];
        SZrAstNode *weakDecl = ast->data.script.statements->nodes[2];
        SZrAstNode *messageDecl = ast->data.script.statements->nodes[3];
        SZrAstNode *templateLiteral;

        TEST_ASSERT_NOT_NULL(ownedDecl);
        TEST_ASSERT_NOT_NULL(sharedDecl);
        TEST_ASSERT_NOT_NULL(weakDecl);
        TEST_ASSERT_NOT_NULL(messageDecl);
        TEST_ASSERT_EQUAL_INT(ZR_AST_VARIABLE_DECLARATION, ownedDecl->type);
        TEST_ASSERT_EQUAL_INT(ZR_AST_VARIABLE_DECLARATION, sharedDecl->type);
        TEST_ASSERT_EQUAL_INT(ZR_AST_VARIABLE_DECLARATION, weakDecl->type);
        TEST_ASSERT_EQUAL_INT(ZR_AST_VARIABLE_DECLARATION, messageDecl->type);
        TEST_ASSERT_NOT_NULL(ownedDecl->data.variableDeclaration.typeInfo);
        TEST_ASSERT_NOT_NULL(sharedDecl->data.variableDeclaration.typeInfo);
        TEST_ASSERT_NOT_NULL(weakDecl->data.variableDeclaration.typeInfo);
        TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_QUALIFIER_UNIQUE,
                              ownedDecl->data.variableDeclaration.typeInfo->ownershipQualifier);
        TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_QUALIFIER_SHARED,
                              sharedDecl->data.variableDeclaration.typeInfo->ownershipQualifier);
        TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_QUALIFIER_WEAK,
                              weakDecl->data.variableDeclaration.typeInfo->ownershipQualifier);
        templateLiteral = messageDecl->data.variableDeclaration.value;
        TEST_ASSERT_NOT_NULL(templateLiteral);
        TEST_ASSERT_EQUAL_INT(ZR_AST_TEMPLATE_STRING_LITERAL, templateLiteral->type);
        TEST_ASSERT_NOT_NULL(templateLiteral->data.templateStringLiteral.segments);
        TEST_ASSERT_EQUAL_INT(3, (int)templateLiteral->data.templateStringLiteral.segments->count);
        TEST_ASSERT_EQUAL_INT(ZR_AST_STRING_LITERAL,
                              templateLiteral->data.templateStringLiteral.segments->nodes[0]->type);
        TEST_ASSERT_EQUAL_INT(ZR_AST_INTERPOLATED_SEGMENT,
                              templateLiteral->data.templateStringLiteral.segments->nodes[1]->type);
    }

    ZrParser_Ast_Free(state, ast);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_using_statement_compilation_records_cleanup_plan(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Semantic - Using Statement Cleanup Plan";

    TEST_START(testSummary);
    timer.startTime = clock();

    SZrState *state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    SZrCompilerState *cs = create_test_compiler_state(state);
    TEST_ASSERT_NOT_NULL(cs);
    TEST_ASSERT_NOT_NULL(cs->semanticContext);

    TEST_INFO("Using statement semantic plan",
              "Testing that compiling a using statement appends deterministic cleanup metadata");

    TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterType(
        state, cs->typeEnv, ZrCore_String_Create(state, "Resource", 8)));

    {
        const char *source =
                "var resource = \"x\";\n"
                "using resource;\n"
                "var owned: Unique<Resource>;\n"
                "using owned;";
        SZrString *sourceName =
                ZrCore_String_Create(state, "using_cleanup_test.zr", strlen("using_cleanup_test.zr"));
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *resourceDecl;
        SZrAstNode *usingStmt;
        SZrAstNode *ownedDecl;
        SZrAstNode *ownedUsingStmt;
        const SZrDeterministicCleanupStep *step;
        const SZrDeterministicCleanupStep *ownedStep;

        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(4, (int)ast->data.script.statements->count);

        resourceDecl = ast->data.script.statements->nodes[0];
        TEST_ASSERT_NOT_NULL(resourceDecl);
        TEST_ASSERT_EQUAL_INT(ZR_AST_VARIABLE_DECLARATION, resourceDecl->type);

        usingStmt = ast->data.script.statements->nodes[1];
        TEST_ASSERT_NOT_NULL(usingStmt);
        TEST_ASSERT_EQUAL_INT(ZR_AST_USING_STATEMENT, usingStmt->type);

        ownedDecl = ast->data.script.statements->nodes[2];
        TEST_ASSERT_NOT_NULL(ownedDecl);
        TEST_ASSERT_EQUAL_INT(ZR_AST_VARIABLE_DECLARATION, ownedDecl->type);

        ownedUsingStmt = ast->data.script.statements->nodes[3];
        TEST_ASSERT_NOT_NULL(ownedUsingStmt);
        TEST_ASSERT_EQUAL_INT(ZR_AST_USING_STATEMENT, ownedUsingStmt->type);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        TEST_ASSERT_EQUAL_INT(0, (int)cs->scopeStack.length);
        enter_scope(cs);
        TEST_ASSERT_EQUAL_INT(1, (int)cs->scopeStack.length);

        ZrParser_Statement_Compile(cs, resourceDecl);
        TEST_ASSERT_FALSE(cs->hasError);
        ZrParser_Statement_Compile(cs, usingStmt);
        TEST_ASSERT_FALSE(cs->hasError);
        ZrParser_Statement_Compile(cs, ownedDecl);
        TEST_ASSERT_FALSE(cs->hasError);
        ZrParser_Statement_Compile(cs, ownedUsingStmt);

        TEST_ASSERT_FALSE(cs->hasError);
        TEST_ASSERT_EQUAL_INT(2, (int)cs->semanticContext->cleanupPlan.length);

        step = (const SZrDeterministicCleanupStep *)ZrCore_Array_Get(&cs->semanticContext->cleanupPlan, 0);
        TEST_ASSERT_NOT_NULL(step);
        TEST_ASSERT_TRUE(step->regionId > 0);
        TEST_ASSERT_TRUE(step->symbolId > 0);
        TEST_ASSERT_TRUE(step->callsClose);
        TEST_ASSERT_TRUE(step->callsDestructor);
        TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_QUALIFIER_NONE, step->ownershipQualifier);
        TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_BUILTIN_KIND_NONE, step->ownershipBuiltinKind);

        ownedStep = (const SZrDeterministicCleanupStep *)ZrCore_Array_Get(&cs->semanticContext->cleanupPlan, 1);
        TEST_ASSERT_NOT_NULL(ownedStep);
        TEST_ASSERT_TRUE(ownedStep->regionId > 0);
        TEST_ASSERT_TRUE(ownedStep->symbolId > 0);
        TEST_ASSERT_TRUE(ownedStep->callsClose);
        TEST_ASSERT_TRUE(ownedStep->callsDestructor);
        TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_QUALIFIER_UNIQUE, ownedStep->ownershipQualifier);
        TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_BUILTIN_KIND_DROP, ownedStep->ownershipBuiltinKind);

        exit_scope(cs);
        TEST_ASSERT_EQUAL_INT(0, (int)cs->scopeStack.length);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
    }

    destroy_test_compiler_state(cs);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_using_statement_cleanup_plan_records_ownership_generic_kind(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Semantic - Using Cleanup Ownership Generic Kind";

    TEST_START(testSummary);
    timer.startTime = clock();

    SZrState *state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    SZrCompilerState *cs = create_test_compiler_state(state);
    TEST_ASSERT_NOT_NULL(cs);
    TEST_ASSERT_NOT_NULL(cs->semanticContext);

    TEST_INFO("Using owner cleanup semantic plan",
              "Testing that using a Unique<T> resource records ownership-generic cleanup metadata for release lowering");

    TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterType(
        state, cs->typeEnv, ZrCore_String_Create(state, "Resource", 8)));

    {
        const char *source =
                "var resource: Unique<Resource>;\n"
                "using resource;";
        SZrString *sourceName =
                ZrCore_String_Create(state,
                                     "using_owner_cleanup_generic_test.zr",
                                     strlen("using_owner_cleanup_generic_test.zr"));
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *resourceDecl;
        SZrAstNode *usingStmt;
        const SZrDeterministicCleanupStep *step;

        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        resourceDecl = ast->data.script.statements->nodes[0];
        usingStmt = ast->data.script.statements->nodes[1];
        TEST_ASSERT_NOT_NULL(resourceDecl);
        TEST_ASSERT_NOT_NULL(usingStmt);
        TEST_ASSERT_EQUAL_INT(ZR_AST_VARIABLE_DECLARATION, resourceDecl->type);
        TEST_ASSERT_EQUAL_INT(ZR_AST_USING_STATEMENT, usingStmt->type);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        TEST_ASSERT_EQUAL_INT(0, (int)cs->scopeStack.length);
        enter_scope(cs);
        TEST_ASSERT_EQUAL_INT(1, (int)cs->scopeStack.length);

        ZrParser_Statement_Compile(cs, resourceDecl);
        TEST_ASSERT_FALSE(cs->hasError);
        ZrParser_Statement_Compile(cs, usingStmt);

        TEST_ASSERT_FALSE(cs->hasError);
        TEST_ASSERT_EQUAL_INT(1, (int)cs->semanticContext->cleanupPlan.length);

        step = (const SZrDeterministicCleanupStep *)ZrCore_Array_Get(&cs->semanticContext->cleanupPlan, 0);
        TEST_ASSERT_NOT_NULL(step);
        TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_QUALIFIER_UNIQUE, step->ownershipQualifier);
        TEST_ASSERT_EQUAL_INT(ZR_OWNERSHIP_BUILTIN_KIND_DROP, step->ownershipBuiltinKind);
        TEST_ASSERT_TRUE(step->callsClose);
        TEST_ASSERT_TRUE(step->callsDestructor);

        exit_scope(cs);
        TEST_ASSERT_EQUAL_INT(0, (int)cs->scopeStack.length);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
    }

    destroy_test_compiler_state(cs);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_template_string_compilation_records_semantic_segments(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Semantic - Template String Segments";

    TEST_START(testSummary);
    timer.startTime = clock();

    SZrState *state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    SZrCompilerState *cs = create_test_compiler_state(state);
    TEST_ASSERT_NOT_NULL(cs);
    TEST_ASSERT_NOT_NULL(cs->semanticContext);

    TEST_INFO("Template string semantic segments",
              "Testing that template-string compilation stores ordered static and interpolation segments");

    {
        const char *source = "`hello ${1}`;";
        SZrString *sourceName = ZrCore_String_Create(state, "template_segments_test.zr", 25);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *exprStmt;
        SZrAstNode *templateLiteral;
        const SZrTemplateSegment *first;
        const SZrTemplateSegment *second;
        const SZrTemplateSegment *third;

        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(1, (int)ast->data.script.statements->count);

        exprStmt = ast->data.script.statements->nodes[0];
        TEST_ASSERT_NOT_NULL(exprStmt);
        TEST_ASSERT_EQUAL_INT(ZR_AST_EXPRESSION_STATEMENT, exprStmt->type);
        templateLiteral = exprStmt->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(templateLiteral);
        TEST_ASSERT_EQUAL_INT(ZR_AST_TEMPLATE_STRING_LITERAL, templateLiteral->type);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        ZrParser_Expression_Compile(cs, templateLiteral);

        TEST_ASSERT_FALSE(cs->hasError);
        TEST_ASSERT_EQUAL_INT(3, (int)cs->semanticContext->templateSegments.length);

        first = (const SZrTemplateSegment *)ZrCore_Array_Get(&cs->semanticContext->templateSegments, 0);
        second = (const SZrTemplateSegment *)ZrCore_Array_Get(&cs->semanticContext->templateSegments, 1);
        third = (const SZrTemplateSegment *)ZrCore_Array_Get(&cs->semanticContext->templateSegments, 2);

        TEST_ASSERT_NOT_NULL(first);
        TEST_ASSERT_NOT_NULL(second);
        TEST_ASSERT_NOT_NULL(third);

        TEST_ASSERT_FALSE(first->isInterpolation);
        TEST_ASSERT_NOT_NULL(first->staticText);
        TEST_ASSERT_EQUAL_STRING("hello ", ZrCore_String_GetNativeString(first->staticText));

        TEST_ASSERT_TRUE(second->isInterpolation);
        TEST_ASSERT_NOT_NULL(second->expression);
        TEST_ASSERT_EQUAL_INT(ZR_AST_INTEGER_LITERAL, second->expression->type);

        TEST_ASSERT_FALSE(third->isInterpolation);
        TEST_ASSERT_NOT_NULL(third->staticText);
        TEST_ASSERT_EQUAL_STRING("", ZrCore_String_GetNativeString(third->staticText));

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
    }

    destroy_test_compiler_state(cs);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_template_string_literal_is_string(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Template String Literal";

    TEST_START(testSummary);
    timer.startTime = clock();

    SZrState *state = create_test_state();
    TEST_ASSERT_NOT_NULL(state);

    SZrCompilerState *cs = create_test_compiler_state(state);
    TEST_ASSERT_NOT_NULL(cs);

    TEST_INFO("Template string literal type inference", "Testing type inference for `hello ${1}`");

    {
        const char *source = "`hello ${1}`;";
        SZrString *sourceName = ZrCore_String_Create(state, "template_string_test.zr", 23);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;
        TZrBool success;

        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_TRUE(ast->data.script.statements->count > 0);
        TEST_ASSERT_EQUAL_INT(ZR_AST_EXPRESSION_STATEMENT,
                              ast->data.script.statements->nodes[0]->type);

        expr = ast->data.script.statements->nodes[0]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);
        TEST_ASSERT_EQUAL_INT(ZR_AST_TEMPLATE_STRING_LITERAL, expr->type);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        success = ZrParser_ExpressionType_Infer(cs, expr, &result);

        TEST_ASSERT_TRUE(success);
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_STRING, result.baseType);

        ZrParser_InferredType_Free(state, &result);
        ZrParser_Ast_Free(state, ast);
    }

    destroy_test_compiler_state(cs);
    destroy_test_state(state);

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_import_native_module_keeps_module_name(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Import Native Module Keeps Module Name";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source = "let math = import(\"zr.math\");";
        SZrString *sourceName = ZrCore_String_Create(state, "native_import_test.zr", 21);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;
        TZrBool success;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_TRUE(ast->data.script.statements->count > 0);
        TEST_ASSERT_EQUAL_INT(ZR_AST_VARIABLE_DECLARATION,
                              ast->data.script.statements->nodes[0]->type);

        expr = ast->data.script.statements->nodes[0]->data.variableDeclaration.value;
        TEST_ASSERT_NOT_NULL(expr);
        TEST_ASSERT_EQUAL_INT(ZR_AST_IMPORT_EXPRESSION, expr->type);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        success = ZrParser_ExpressionType_Infer(cs, expr, &result);

        TEST_ASSERT_TRUE(success);
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("zr.math", ZrCore_String_GetNativeString(result.typeName));

        ZrParser_InferredType_Free(state, &result);
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_import_function_member_preserves_metadata_signature_identity(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Native Import Function Member Preserves Metadata Signature Identity";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source = "let math = import(\"zr.math\");";
        SZrString *sourceName = ZrCore_String_Create(state, "native_import_signature_identity_test.zr", 40);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        const SZrTypePrototypeInfo *modulePrototype;
        const SZrTypeMemberInfo *sqrtMember;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(1, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        modulePrototype = find_test_type_prototype(cs, "zr.math");
        TEST_ASSERT_NOT_NULL(modulePrototype);
        sqrtMember = find_test_type_member(modulePrototype, "sqrt");
        TEST_ASSERT_NOT_NULL(sqrtMember);
        TEST_ASSERT_EQUAL_UINT32(ZR_METADATA_TABLE_MEMBER_DEF,
                                 ZR_METADATA_TOKEN_TABLE(sqrtMember->metadataToken));
        TEST_ASSERT_EQUAL_UINT32(ZR_METADATA_TABLE_SIGNATURE,
                                 ZR_METADATA_TOKEN_TABLE(sqrtMember->signatureToken));
        TEST_ASSERT_TRUE(sqrtMember->signatureHash != 0);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_move_only_struct_assignment_rejects_implicit_copy(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Move-Only Struct Assignment Rejects Implicit Copy";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        SZrTypePrototypeInfo handleBoxInfo;
        SZrInferredType leftType;
        SZrInferredType rightType;
        SZrFileRange location = {{0, 1, 1}, {0, 1, 8}, ZR_NULL};

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);

        init_test_type_prototype(state, &handleBoxInfo, "HandleBox", ZR_OBJECT_PROTOTYPE_TYPE_STRUCT);
        add_test_field_member(state,
                              &handleBoxInfo,
                              "resource",
                              "int",
                              ZR_OWNERSHIP_QUALIFIER_UNIQUE);
        register_test_type_prototype(state, cs, &handleBoxInfo);

        init_test_object_type(state, &leftType, "HandleBox", ZR_OWNERSHIP_QUALIFIER_NONE);
        init_test_object_type(state, &rightType, "HandleBox", ZR_OWNERSHIP_QUALIFIER_NONE);

        cs->hasError = ZR_FALSE;
        cs->errorMessage = ZR_NULL;
        TEST_ASSERT_FALSE(ZrParser_AssignmentCompatibility_Check(cs, &leftType, &rightType, location));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "move-only struct"));

        ZrParser_InferredType_Free(state, &leftType);
        ZrParser_InferredType_Free(state, &rightType);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_move_only_struct_argument_rejects_by_value_call(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Move-Only Struct Argument Rejects By-Value Call";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source = "return Observe(box);";
        SZrString *sourceName = ZrCore_String_Create(state, "move_only_struct_call_test.zr", 29);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType boxType;
        SZrInferredType result;
        SZrTypePrototypeInfo handleBoxInfo;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(1, (int)ast->data.script.statements->count);

        init_test_type_prototype(state, &handleBoxInfo, "HandleBox", ZR_OBJECT_PROTOTYPE_TYPE_STRUCT);
        add_test_field_member(state,
                              &handleBoxInfo,
                              "resource",
                              "int",
                              ZR_OWNERSHIP_QUALIFIER_UNIQUE);
        register_test_type_prototype(state, cs, &handleBoxInfo);
        register_test_function_with_one_param(state,
                                              cs,
                                              "Observe",
                                              ZR_VALUE_TYPE_INT64,
                                              ZR_NULL,
                                              ZR_VALUE_TYPE_OBJECT,
                                              "HandleBox",
                                              ZR_OWNERSHIP_QUALIFIER_NONE);

        init_test_object_type(state, &boxType, "HandleBox", ZR_OWNERSHIP_QUALIFIER_NONE);
        TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_RegisterVariable(state,
                                                                   cs->typeEnv,
                                                                   create_test_string(state, "box"),
                                                                   &boxType));
        ZrParser_InferredType_Free(state, &boxType);

        expr = ast->data.script.statements->nodes[0]->data.returnStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        cs->hasError = ZR_FALSE;
        cs->errorMessage = ZR_NULL;
        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "move-only struct"));
        ZrParser_InferredType_Free(state, &result);

        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_type_query_returns_reflection_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Type Query Returns Reflection Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let math = import(\"zr.math\");\n"
                "var reflection = typeof(math);";
        SZrString *sourceName = ZrCore_String_Create(state, "type_query_inference_test.zr", 28);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.variableDeclaration.value;
        TEST_ASSERT_NOT_NULL(expr);
        TEST_ASSERT_EQUAL_INT(ZR_AST_TYPE_QUERY_EXPRESSION, expr->type);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("zr.reflection.Type", ZrCore_String_GetNativeString(result.typeName));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_convert_function_ast_type_to_callable_inferred_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Convert fn AST Type To Callable";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source = "var f: fn(int) -> int = null;";
        SZrString *sourceName = ZrCore_String_Create(state, "function_type_convert_test.zr", 29);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *decl;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(1, (int)ast->data.script.statements->count);

        decl = ast->data.script.statements->nodes[0];
        TEST_ASSERT_NOT_NULL(decl);
        TEST_ASSERT_EQUAL_INT(ZR_AST_VARIABLE_DECLARATION, decl->type);
        TEST_ASSERT_NOT_NULL(decl->data.variableDeclaration.typeInfo);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(
                ZrParser_AstTypeToInferredType_Convert(cs, decl->data.variableDeclaration.typeInfo, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_CLOSURE, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("fn(int) -> int", ZrCore_String_GetNativeString(result.typeName));

        ZrParser_InferredType_Free(state, &result);
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_function_type_annotation_accepts_lambda_assignment(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - fn Annotation Accepts Lambda Assignment";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source = "var f: fn(int) -> int = fn(x: int): int => { return x; };";
        SZrString *sourceName = ZrCore_String_Create(state, "function_type_lambda_assign_test.zr", 35);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(1, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_type_query_callable_value_returns_reflection_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - typeof Callable Value Returns Reflection Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "var callable: fn(int) -> int = null;"
                "var reflection = typeof(callable);";
        SZrString *sourceName = ZrCore_String_Create(state, "callable_type_query_test.zr", 27);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.variableDeclaration.value;
        TEST_ASSERT_NOT_NULL(expr);
        TEST_ASSERT_EQUAL_INT(ZR_AST_TYPE_QUERY_EXPRESSION, expr->type);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("zr.reflection.Type", ZrCore_String_GetNativeString(result.typeName));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_iteration_names_require_explicit_import(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Iteration Names Require Explicit Import";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "var iter: Iterable<int> = null;\n";
        SZrString *sourceName = ZrCore_String_Create(state, "builtin_names_require_import_test.zr", 37);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(1, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Iterable"));
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "zr.iteration.Iterable"));

        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_iteration_names_accept_module_qualified_and_destructured_imports(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Iteration Names Accept Module Qualified And Destructured Imports";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let iteration = import(\"zr.iteration\");\n"
                "var iter: iteration.Iterator<int> = null;\n";
        SZrString *sourceName = ZrCore_String_Create(state, "builtin_names_explicit_import_ok_test.zr", 41);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        for (TZrSize index = 0; index < 2; index++) {
            compile_test_top_level_statement(cs, ast->data.script.statements->nodes[index]);
            TEST_ASSERT_FALSE(cs->hasError);
        }

        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_builtin_value_helpers_require_explicit_import(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Builtin Value Helpers Require Explicit Import";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let builtin = import(\"zr.builtin\");\n"
                "builtin.Object.type(null);\n"
                "Object.type(null);\n";
        SZrString *sourceName = ZrCore_String_Create(state, "builtin_value_helpers_require_import_test.zr", 45);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(3, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[2]);
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Object"));
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "zr.builtin.Object"));

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_legacy_builtin_aliases_fail_with_canonical_diagnostics(void) {
    typedef struct {
        const char *source;
        const char *legacyName;
        const char *canonicalName;
    } LegacyBuiltinDiagnosticCase;

    static const LegacyBuiltinDiagnosticCase cases[] = {
            {"var iter: IEnumerable<int> = null;\n", "IEnumerable", "IEnumerable"},
            {"var iter: IEnumerator<int> = null;\n", "IEnumerator", "IEnumerator"},
            {"var items: ArrayLike<int> = null;\n", "ArrayLike", "zr.builtin.IArrayLike"},
            {"var item: Equatable<int> = null;\n", "Equatable", "zr.builtin.IEquatable"},
            {"var item: Hashable = null;\n", "Hashable", "zr.builtin.IHashable"},
            {"var item: Comparable<int> = null;\n", "Comparable", "zr.builtin.IComparable"},
            {"var meta: zr.system.reflect.Type = null;\n", "zr.system.reflect", ZR_NULL},
            {"var meta: zr.system.reflect.CallableType = null;\n",
             "zr.system.reflect",
             ZR_NULL}
    };
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Legacy Builtin Aliases Fail With Canonical Diagnostics";

    TEST_START(testSummary);
    timer.startTime = clock();

    for (TZrSize index = 0; index < ZR_ARRAY_COUNT(cases); index++) {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        SZrString *sourceName;
        SZrAstNode *ast;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);

        sourceName = ZrCore_String_Create(state, "legacy_builtin_alias_diagnostic_test.zr", 39);
        ast = ZrParser_Parse(state, cases[index].source, strlen(cases[index].source), sourceName);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(1, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, cases[index].legacyName));
        if (cases[index].canonicalName != ZR_NULL) {
            TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, cases[index].canonicalName));
        }

        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void assert_type_inference_function_type_value_alias_case(void) {
    SZrState *state = create_test_state();
    SZrCompilerState *cs = create_test_compiler_state(state);
    const char *source = "var callback: fn(int) -> int = fn(value: int): int => { return value; };";
    SZrString *sourceName = ZrCore_String_Create(state, "type_value_alias_inference_test.zr", 34);
    SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(cs);
    TEST_ASSERT_NOT_NULL(ast);
    TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
    TEST_ASSERT_NOT_NULL(ast->data.script.statements);
    TEST_ASSERT_EQUAL_INT(1, (int)ast->data.script.statements->count);

    cs->scriptAst = ast;
    compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
    TEST_ASSERT_FALSE(cs->hasError);

    ZrParser_Ast_Free(state, ast);
    destroy_test_compiler_state(cs);
    destroy_test_state(state);
}

static void assert_type_inference_array_type_value_alias_case(void) {
    SZrState *state = create_test_state();
    SZrCompilerState *cs = create_test_compiler_state(state);
    const char *source =
            "var values: int[] = [1, 2, 3];\n"
            "let container = import(\"zr.container\");\n"
            "var jagged: container.Array<int[]> = new container.Array<int[]>();";
    SZrString *sourceName = ZrCore_String_Create(state, "array_type_value_alias_inference_test.zr", 40);
    SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_NOT_NULL(cs);
    TEST_ASSERT_NOT_NULL(ast);
    TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
    TEST_ASSERT_NOT_NULL(ast->data.script.statements);
    TEST_ASSERT_EQUAL_INT(3, (int)ast->data.script.statements->count);

    cs->scriptAst = ast;
    compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
    TEST_ASSERT_FALSE(cs->hasError);
    compile_test_top_level_statement(cs, ast->data.script.statements->nodes[1]);
    TEST_ASSERT_FALSE(cs->hasError);
    compile_test_top_level_statement(cs, ast->data.script.statements->nodes[2]);
    TEST_ASSERT_FALSE(cs->hasError);
    compile_test_top_level_statement(cs, ast->data.script.statements->nodes[2]);
    TEST_ASSERT_FALSE(cs->hasError);

    ZrParser_Ast_Free(state, ast);
    destroy_test_compiler_state(cs);
    destroy_test_state(state);
}

static void test_type_inference_type_value_aliases_can_be_used_in_type_position(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Current Callable And Collection Type Annotations";

    TEST_START(testSummary);
    timer.startTime = clock();

    assert_type_inference_function_type_value_alias_case();
    assert_type_inference_array_type_value_alias_case();

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_prototype_construction_returns_native_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Native Prototype Construction Returns Native Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let math = import(\"zr.math\");"
                "init math.Vector3(1.0, 2.0, 3.0);";
        SZrString *sourceName = ZrCore_String_Create(state, "native_vector3_type_test.zr", 27);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Vector3", ZrCore_String_GetNativeString(result.typeName));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_constructor_resolves_module_variable_binding(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Native Constructor Resolves Module Variable Binding";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let math = import(\"zr.math\");\n"
                "fn run() {\n"
                "    var vector = init math.Vector3(1.0, 2.0, 3.0);\n"
                "}\n";
        SZrString *sourceName = ZrCore_String_Create(state, "native_module_alias_construct_test.zr", 37);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrVariableDeclaration *moduleDeclaration;
        SZrAstNode *functionNode;
        SZrAstNode *vectorDeclarationNode;
        SZrInferredType moduleType;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        moduleDeclaration = &ast->data.script.statements->nodes[0]->data.variableDeclaration;
        functionNode = ast->data.script.statements->nodes[1];
        TEST_ASSERT_NOT_NULL(moduleDeclaration->pattern);
        TEST_ASSERT_NOT_NULL(moduleDeclaration->value);
        TEST_ASSERT_NOT_NULL(functionNode);
        TEST_ASSERT_EQUAL_INT(ZR_AST_FUNCTION_DECLARATION, functionNode->type);
        TEST_ASSERT_NOT_NULL(functionNode->data.functionDeclaration.body);
        TEST_ASSERT_NOT_NULL(functionNode->data.functionDeclaration.body->data.block.body);
        TEST_ASSERT_EQUAL_INT(1, (int)functionNode->data.functionDeclaration.body->data.block.body->count);

        vectorDeclarationNode = functionNode->data.functionDeclaration.body->data.block.body->nodes[0];
        TEST_ASSERT_NOT_NULL(vectorDeclarationNode);
        TEST_ASSERT_EQUAL_INT(ZR_AST_VARIABLE_DECLARATION, vectorDeclarationNode->type);

        cs->scriptAst = ast;
        ZrParser_InferredType_Init(state, &moduleType, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, moduleDeclaration->value, &moduleType));
        TEST_ASSERT_NOT_NULL(moduleType.typeName);
        TEST_ASSERT_EQUAL_STRING("zr.math", ZrCore_String_GetNativeString(moduleType.typeName));
        ZrParser_TypeEnvironment_RegisterVariable(state,
                                                   cs->typeEnv,
                                                   moduleDeclaration->pattern->data.identifier.name,
                                                   &moduleType);
        ZrParser_InferredType_Free(state, &moduleType);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(
                cs,
                vectorDeclarationNode->data.variableDeclaration.value,
                &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Vector3", ZrCore_String_GetNativeString(result.typeName));

        ZrParser_InferredType_Free(state, &result);
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_generic_iterable_propagates_protocol(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Native Generic Iterable Propagates Protocol";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let container = import(\"zr.container\");\n"
                "fn run() {\n"
                "    var values = new container.Array<int>();\n"
                "}\n";
        SZrString *sourceName = ZrCore_String_Create(state, "native_generic_iterable_protocol_test.zr", 40);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrVariableDeclaration *moduleDeclaration;
        SZrAstNode *functionNode;
        SZrAstNode *valuesDeclarationNode;
        SZrInferredType moduleType;
        SZrInferredType valuesType;
        SZrInferredType elementType;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        moduleDeclaration = &ast->data.script.statements->nodes[0]->data.variableDeclaration;
        functionNode = ast->data.script.statements->nodes[1];
        TEST_ASSERT_NOT_NULL(moduleDeclaration->pattern);
        TEST_ASSERT_NOT_NULL(moduleDeclaration->value);
        TEST_ASSERT_NOT_NULL(functionNode);
        TEST_ASSERT_EQUAL_INT(ZR_AST_FUNCTION_DECLARATION, functionNode->type);
        TEST_ASSERT_NOT_NULL(functionNode->data.functionDeclaration.body);
        TEST_ASSERT_NOT_NULL(functionNode->data.functionDeclaration.body->data.block.body);
        TEST_ASSERT_EQUAL_INT(1, (int)functionNode->data.functionDeclaration.body->data.block.body->count);

        valuesDeclarationNode = functionNode->data.functionDeclaration.body->data.block.body->nodes[0];
        TEST_ASSERT_NOT_NULL(valuesDeclarationNode);
        TEST_ASSERT_EQUAL_INT(ZR_AST_VARIABLE_DECLARATION, valuesDeclarationNode->type);

        cs->scriptAst = ast;
        ZrParser_InferredType_Init(state, &moduleType, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, moduleDeclaration->value, &moduleType));
        ZrParser_TypeEnvironment_RegisterVariable(state,
                                                   cs->typeEnv,
                                                   moduleDeclaration->pattern->data.identifier.name,
                                                   &moduleType);
        ZrParser_InferredType_Free(state, &moduleType);

        ZrParser_InferredType_Init(state, &valuesType, ZR_VALUE_TYPE_OBJECT);
        ZrParser_InferredType_Init(state, &elementType, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(
                cs,
                valuesDeclarationNode->data.variableDeclaration.value,
                &valuesType));
        TEST_ASSERT_NOT_NULL(valuesType.typeName);
        TEST_ASSERT_EQUAL_STRING("Array<int>", ZrCore_String_GetNativeString(valuesType.typeName));
        TEST_ASSERT_TRUE((valuesType.protocolMask & ZR_PROTOCOL_BIT(ZR_PROTOCOL_ID_ITERABLE)) != 0);
        TEST_ASSERT_TRUE(bind_foreach_element_type_from_inferred_iterable(cs, &valuesType, &elementType));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, elementType.baseType);

        ZrParser_InferredType_Free(state, &elementType);
        ZrParser_InferredType_Free(state, &valuesType);
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_rejects_ordinary_prototype_call(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Rejects Ordinary Prototype Call";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let math = import(\"zr.math\");"
                "math.Vector3(1.0, 2.0, 3.0);";
        SZrString *sourceName = ZrCore_String_Create(state, "native_vector3_plain_call_test.zr", 33);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage,
                                    "Prototype references are not callable; use init Type(...) for values or new Type(...) for GC classes"));
        ZrParser_InferredType_Free(state, &result);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_boxed_new_returns_registered_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Native Boxed New Returns Registered Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let math = import(\"zr.math\");"
                "new math.Tensor([2, 2], [1.0, 2.0, 3.0, 4.0]);";
        SZrString *sourceName = ZrCore_String_Create(state, "native_tensor_new_type_test.zr", 30);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Tensor", ZrCore_String_GetNativeString(result.typeName));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_enum_construction_returns_enum_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Native Enum Construction Returns Enum Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let probe = import(\"probe.native_shapes\");"
                "init probe.NativeMode(1);";
        SZrString *sourceName = ZrCore_String_Create(state, "native_enum_type_test.zr", 24);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_TRUE(register_probe_native_module(state));
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("NativeMode", ZrCore_String_GetNativeString(result.typeName));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_enum_member_access_returns_enum_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Native Enum Member Access Returns Enum Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let probe = import(\"probe.native_shapes\");"
                "probe.NativeMode.On;";
        SZrString *sourceName = ZrCore_String_Create(state, "native_enum_member_type_test.zr", 31);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_TRUE(register_probe_native_module(state));
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("NativeMode", ZrCore_String_GetNativeString(result.typeName));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_interface_construction_is_rejected(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Native Interface Construction Is Rejected";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let probe = import(\"probe.native_shapes\");"
                "new probe.NativeReadable();";
        SZrString *sourceName = ZrCore_String_Create(state, "native_interface_new_test.zr", 28);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_TRUE(register_probe_native_module(state));
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Interfaces cannot be constructed"));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_interface_members_flow_through_implements_chain(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Native Interface Members Flow Through Implements Chain";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let {NativeDevice} = import(\"probe.native_shapes\");"
                "var device: NativeDevice = null;"
                "device.read();";
        SZrString *sourceName = ZrCore_String_Create(state, "native_interface_chain_type_test.zr", 36);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_TRUE(register_probe_native_module(state));
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(3, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[2]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_extern_function_call_uses_declared_return_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Extern Function Call Uses Declared Return Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "native extern(\"fixture\") {\n"
                "  #zr.ffi.entry(\"zr_ffi_add_i32\")# fn Add(lhs: i32, rhs: i32): i32;\n"
                "}\n"
                "return Add(<i32> 2, <i32> 4);";
        SZrString *sourceName = ZrCore_String_Create(state, "source_extern_function_type_test.zr", 35);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        cs->scriptAst = ast;
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        TEST_ASSERT_EQUAL_INT(ZR_AST_RETURN_STATEMENT, ast->data.script.statements->nodes[1]->type);
        expr = ast->data.script.statements->nodes[1]->data.returnStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT32, result.baseType);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_extern_enum_member_access_returns_enum_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Extern Enum Member Access Returns Enum Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "native extern(\"fixture\") {\n"
                "  #zr.ffi.underlying(\"i32\")#\n"
                "  enum Mode {\n"
                "    #zr.ffi.value(0)# Off,\n"
                "    #zr.ffi.value(1)# On\n"
                "  }\n"
                "}\n"
                "Mode.On;";
        SZrString *sourceName = ZrCore_String_Create(state, "source_extern_enum_member_type_test.zr", 38);
        SZrAstNode *ast = ZR_NULL;
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        TEST_ASSERT_NOT_NULL(ast);
        cs->scriptAst = ast;
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Mode", ZrCore_String_GetNativeString(result.typeName));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_extern_struct_construction_returns_struct_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Extern Struct Construction Returns Struct Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "native extern(\"fixture\") {\n"
                "  struct Pair {\n"
                "    var x:i32;\n"
                "    var y:i32;\n"
                "  }\n"
                "}\n"
                "init Pair(1, 2);";
        SZrString *sourceName = ZrCore_String_Create(state, "source_extern_struct_construct_type_test.zr", 42);
        SZrAstNode *ast = ZR_NULL;
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        TEST_ASSERT_NOT_NULL(ast);
        cs->scriptAst = ast;
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Pair", ZrCore_String_GetNativeString(result.typeName));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_generic_boxed_new_returns_closed_registered_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Native Generic Boxed New Returns Closed Registered Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let {NativeBox} = import(\"probe.native_shapes\");"
                "new NativeBox<int>();";
        SZrString *sourceName = ZrCore_String_Create(state, "native_generic_box_new_type_test.zr", 35);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;
        SZrInferredType *elementType;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_TRUE(register_probe_native_module(state));
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("NativeBox<int>", ZrCore_String_GetNativeString(result.typeName));
        TEST_ASSERT_EQUAL_UINT32(1, (TZrUInt32)result.elementTypes.length);
        elementType = (SZrInferredType *)ZrCore_Array_Get(&result.elementTypes, 0);
        TEST_ASSERT_NOT_NULL(elementType);
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, elementType->baseType);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_generic_constraint_mismatch_is_rejected(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Native Generic Constraint Mismatch Is Rejected";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let {NativeLookup, NativeMode} = import(\"probe.native_shapes\");"
                "new NativeLookup<NativeMode, int>();";
        SZrString *sourceName = ZrCore_String_Create(state, "native_generic_constraint_type_test.zr", 39);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_TRUE(register_probe_native_module(state));
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "does not satisfy constraint"));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_generic_class_boxed_new_returns_closed_registered_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Generic Class Boxed New Returns Closed Registered Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "class Box<T> { var value: T; }\n"
                "new Box<int>();";
        SZrString *sourceName = ZrCore_String_Create(state, "source_generic_box_new_type_test.zr", 35);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        const SZrTypePrototypeInfo *openPrototype;
        const SZrTypePrototypeInfo *closedPrototype;
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        openPrototype = find_test_type_prototype(cs, "Box");
        TEST_ASSERT_NOT_NULL(openPrototype);
        TEST_ASSERT_EQUAL_UINT32(1, (TZrUInt32)openPrototype->genericParameters.length);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Box<int>", ZrCore_String_GetNativeString(result.typeName));

        closedPrototype = find_test_type_prototype(cs, "Box<int>");
        TEST_ASSERT_NOT_NULL(closedPrototype);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_class_boxed_new_succeeds_without_prior_declaration_compile(void) {
    SZrTestTimer timer = {0};
    const char *testSummary =
            "Type Inference - Source Class Boxed New Succeeds Without Prior Declaration Compile";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "class BaseHero {\n"
                "    pub @constructor(seed: int) { }\n"
                "}\n"
                "class BossHero: BaseHero {\n"
                "    pub @constructor(seed: int) super(seed) { }\n"
                "}\n"
                "new BossHero(30);";
        SZrString *sourceName =
                ZrCore_String_Create(state,
                                     "source_class_new_without_compile_type_test.zr",
                                     strlen("source_class_new_without_compile_type_test.zr"));
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(3, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        expr = ast->data.script.statements->nodes[2]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("BossHero", ZrCore_String_GetNativeString(result.typeName));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_generic_class_member_substitutes_closed_field_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Generic Class Member Substitutes Closed Field Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "class Box<T> { pub var value: T; }\n"
                "var box = new Box<int>();\n"
                "box.value;\n"
                "new Box<int>().value;";
        SZrString *sourceName = ZrCore_String_Create(state, "source_generic_box_field_type_test.zr", 37);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *variableExpr = ZR_NULL;
        SZrAstNode *temporaryExpr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(4, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);

        variableExpr = ast->data.script.statements->nodes[2]->data.expressionStatement.expr;
        temporaryExpr = ast->data.script.statements->nodes[3]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(variableExpr);
        TEST_ASSERT_NOT_NULL(temporaryExpr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, variableExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);
        ZrParser_InferredType_Free(state, &result);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, temporaryExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_generic_struct_value_init_returns_closed_registered_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Generic Struct Value Init Returns Closed Registered Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "struct Pair<TLeft, TRight> { var left: TLeft; var right: TRight; }\n"
                "init Pair<int, string>();";
        SZrString *sourceName = ZrCore_String_Create(state, "source_generic_pair_init_type_test.zr", 37);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        const SZrTypePrototypeInfo *openPrototype;
        const SZrTypePrototypeInfo *closedPrototype;
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        openPrototype = find_test_type_prototype(cs, "Pair");
        TEST_ASSERT_NOT_NULL(openPrototype);
        TEST_ASSERT_EQUAL_UINT32(2, (TZrUInt32)openPrototype->genericParameters.length);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Pair<int, string>", ZrCore_String_GetNativeString(result.typeName));

        closedPrototype = find_test_type_prototype(cs, "Pair<int, string>");
        TEST_ASSERT_NOT_NULL(closedPrototype);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_const_generic_boxed_new_returns_closed_registered_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Const Generic Boxed New Returns Closed Registered Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let {Array} = import(\"zr.container\");\n"
                "class Matrix<T, const N: int> { var rows: Array<T>[N]; }\n"
                "new Matrix<int, 2 + 2>();";
        SZrString *sourceName = ZrCore_String_Create(state, "source_const_generic_matrix_new_type_test.zr", 45);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        const SZrTypePrototypeInfo *openPrototype;
        const SZrTypePrototypeInfo *closedPrototype;
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;
        SZrInferredType *constArgument;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(3, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);

        openPrototype = find_test_type_prototype(cs, "Matrix");
        TEST_ASSERT_NOT_NULL(openPrototype);
        TEST_ASSERT_EQUAL_UINT32(2, (TZrUInt32)openPrototype->genericParameters.length);

        expr = ast->data.script.statements->nodes[2]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Matrix<int, 4>", ZrCore_String_GetNativeString(result.typeName));
        TEST_ASSERT_EQUAL_UINT32(2, (TZrUInt32)result.elementTypes.length);

        constArgument = (SZrInferredType *)ZrCore_Array_Get(&result.elementTypes, 1);
        TEST_ASSERT_NOT_NULL(constArgument);
        TEST_ASSERT_NOT_NULL(constArgument->typeName);
        TEST_ASSERT_EQUAL_STRING("4", ZrCore_String_GetNativeString(constArgument->typeName));
        TEST_ASSERT_EQUAL_INT(
                ZR_INFERRED_GENERIC_ARGUMENT_CONST_INT,
                constArgument->genericArgumentKind);
        TEST_ASSERT_EQUAL_INT64(4, constArgument->genericConstIntValue);

        closedPrototype = find_test_type_prototype(cs, "Matrix<int, 4>");
        TEST_ASSERT_NOT_NULL(closedPrototype);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_const_generic_boxed_new_succeeds_without_prior_declaration_compile(void) {
    SZrTestTimer timer = {0};
    const char *testSummary =
            "Type Inference - Source Const Generic Boxed New Succeeds Without Prior Declaration Compile";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let {Array} = import(\"zr.container\");\n"
                "class Matrix<T, const N: int> { var rows: Array<T>[N]; }\n"
                "new Matrix<int, 2 + 2>();";
        SZrString *sourceName =
                ZrCore_String_Create(state,
                                     "source_const_generic_new_without_compile_type_test.zr",
                                     strlen("source_const_generic_new_without_compile_type_test.zr"));
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(3, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[2]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Matrix<int, 4>", ZrCore_String_GetNativeString(result.typeName));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_generic_function_supports_explicit_arguments_and_inference(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Generic Function Supports Explicit Arguments And Inference";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "fn identity<T>(value: T): T { return value; }\n"
                "identity(1);\n"
                "identity<string>(\"hello\");";
        SZrString *sourceName = ZrCore_String_Create(state, "source_generic_function_type_test.zr", 36);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *inferredExpr = ZR_NULL;
        SZrAstNode *explicitExpr = ZR_NULL;
        SZrInferredType result;
        SZrFunctionTypeInfo *functionInfo = ZR_NULL;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(3, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_LookupFunction(cs->typeEnv,
                                                                 ast->data.script.statements->nodes[0]
                                                                         ->data.functionDeclaration.name->name,
                                                                 &functionInfo));
        TEST_ASSERT_NOT_NULL(functionInfo);
        TEST_ASSERT_EQUAL_UINT32(1, (TZrUInt32)functionInfo->genericParameters.length);

        inferredExpr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        explicitExpr = ast->data.script.statements->nodes[2]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(inferredExpr);
        TEST_ASSERT_NOT_NULL(explicitExpr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, inferredExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);
        ZrParser_InferredType_Free(state, &result);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, explicitExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_STRING, result.baseType);
        ZrParser_InferredType_Free(state, &result);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_generic_function_reports_explicit_arity_mismatch(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Generic Function Reports Explicit Arity Mismatch";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "fn identity<T>(value: T): T { return value; }\n"
                "identity<int, string>(1);";
        SZrString *sourceName = ZrCore_String_Create(state, "source_generic_function_arity_diag_test.zr", 41);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Generic function 'identity': expected 1 generic argument(s), got 2"));
        ZrParser_InferredType_Free(state, &result);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_generic_function_reports_cannot_infer_type_argument(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Generic Function Reports Cannot Infer Type Argument";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "fn create<T>(): T { return null; }\n"
                "create();";
        SZrString *sourceName = ZrCore_String_Create(state, "source_generic_function_infer_diag_test.zr", 41);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Generic function 'create': cannot infer generic argument 'T'"));
        ZrParser_InferredType_Free(state, &result);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_generic_function_reports_type_argument_kind_mismatch(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Generic Function Reports Type Argument Kind Mismatch";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "fn identity<T>(value: T): T { return value; }\n"
                "identity<1>(1);";
        SZrString *sourceName = ZrCore_String_Create(state, "source_generic_function_kind_diag_test.zr", 40);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Generic function 'identity': generic argument 'T' expects a type argument"));
        ZrParser_InferredType_Free(state, &result);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_generic_function_reports_conflicting_inference(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Generic Function Reports Conflicting Inference";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "fn pick<T>(left: T, right: T): T { return left; }\n"
                "pick(1, \"two\");";
        SZrString *sourceName = ZrCore_String_Create(state, "source_generic_function_conflict_diag_test.zr", 44);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Generic function 'pick': conflicting inferences for generic argument 'T'"));
        ZrParser_InferredType_Free(state, &result);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_generic_method_supports_explicit_arguments_inference_and_receiver_closure(void) {
    SZrTestTimer timer = {0};
    const char *testSummary =
            "Type Inference - Source Generic Method Supports Explicit Arguments Inference And Receiver Closure";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "class Box<T> {\n"
                "    var value: T;\n"
                "    fn echo<U>(input: U): U { return input; }\n"
                "    fn currentOr<U>(fallback: U): T { return this.value; }\n"
                "}\n"
                "var box = new Box<int>();\n"
                "box.echo(\"hello\");\n"
                "box.echo<string>(\"world\");\n"
                "box.currentOr(\"fallback\");";
        SZrString *sourceName = ZrCore_String_Create(state, "source_generic_method_type_test.zr", 34);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *inferredExpr = ZR_NULL;
        SZrAstNode *explicitExpr = ZR_NULL;
        SZrAstNode *receiverClosedExpr = ZR_NULL;
        SZrInferredType result;
        const SZrTypePrototypeInfo *closedPrototype;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(5, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);

        closedPrototype = find_test_type_prototype(cs, "Box<int>");
        TEST_ASSERT_NOT_NULL(closedPrototype);

        inferredExpr = ast->data.script.statements->nodes[2]->data.expressionStatement.expr;
        explicitExpr = ast->data.script.statements->nodes[3]->data.expressionStatement.expr;
        receiverClosedExpr = ast->data.script.statements->nodes[4]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(inferredExpr);
        TEST_ASSERT_NOT_NULL(explicitExpr);
        TEST_ASSERT_NOT_NULL(receiverClosedExpr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, inferredExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_STRING, result.baseType);
        ZrParser_InferredType_Free(state, &result);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, explicitExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_STRING, result.baseType);
        ZrParser_InferredType_Free(state, &result);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, receiverClosedExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);
        ZrParser_InferredType_Free(state, &result);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_const_generic_method_supports_explicit_arguments_and_inference(void) {
    SZrTestTimer timer = {0};
    const char *testSummary =
            "Type Inference - Source Const Generic Method Supports Explicit Arguments And Inference";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "class Matrix<T, const N: int> { }\n"
                "class Box<T> {\n"
                "    fn shape<const N: int>(value: Matrix<T, N>): Matrix<T, N> { return value; }\n"
                "}\n"
                "var box = new Box<int>();\n"
                "var m = new Matrix<int, 4>();\n"
                "box.shape(m);\n"
                "box.shape<2 + 2>(m);";
        SZrString *sourceName = ZrCore_String_Create(state, "source_const_generic_method_type_test.zr", 41);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *inferredExpr = ZR_NULL;
        SZrAstNode *explicitExpr = ZR_NULL;
        SZrAstNode *inferredCallNode = ZR_NULL;
        const SZrTypePrototypeInfo *closedBoxPrototype = ZR_NULL;
        const SZrTypeMemberInfo *shapeMember = ZR_NULL;
        SZrResolvedCallSignature resolvedSignature;
        EZrGenericCallResolveStatus signatureStatus;
        TZrChar diagnostic[ZR_PARSER_ERROR_BUFFER_LENGTH];
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(6, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[2]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[3]);
        TEST_ASSERT_FALSE(cs->hasError);

        closedBoxPrototype = find_test_type_prototype(cs, "Box<int>");
        TEST_ASSERT_NOT_NULL(closedBoxPrototype);
        for (TZrSize memberIndex = 0; memberIndex < closedBoxPrototype->members.length; memberIndex++) {
            const SZrTypeMemberInfo *candidate =
                    (const SZrTypeMemberInfo *)ZrCore_Array_Get((SZrArray *)&closedBoxPrototype->members, memberIndex);
            if (candidate != ZR_NULL &&
                candidate->name != ZR_NULL &&
                strcmp(ZrCore_String_GetNativeString(candidate->name), "shape") == 0) {
                shapeMember = candidate;
                break;
            }
        }
        TEST_ASSERT_NOT_NULL(shapeMember);
        TEST_ASSERT_EQUAL_UINT32(1, (TZrUInt32)shapeMember->genericParameters.length);
        TEST_ASSERT_EQUAL_UINT32(1, (TZrUInt32)shapeMember->parameterTypes.length);
        TEST_ASSERT_NOT_NULL(shapeMember->returnTypeName);
        TEST_ASSERT_EQUAL_STRING("Matrix<int, N>", ZrCore_String_GetNativeString(shapeMember->returnTypeName));

        inferredExpr = ast->data.script.statements->nodes[4]->data.expressionStatement.expr;
        explicitExpr = ast->data.script.statements->nodes[5]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(inferredExpr);
        TEST_ASSERT_NOT_NULL(explicitExpr);
        TEST_ASSERT_EQUAL_INT(ZR_AST_PRIMARY_EXPRESSION, inferredExpr->type);
        TEST_ASSERT_NOT_NULL(inferredExpr->data.primaryExpression.members);
        TEST_ASSERT_EQUAL_INT(2, (int)inferredExpr->data.primaryExpression.members->count);
        inferredCallNode = inferredExpr->data.primaryExpression.members->nodes[1];
        TEST_ASSERT_NOT_NULL(inferredCallNode);
        TEST_ASSERT_EQUAL_INT(ZR_AST_FUNCTION_CALL, inferredCallNode->type);

        memset(&resolvedSignature, 0, sizeof(resolvedSignature));
        ZrParser_InferredType_Init(state, &resolvedSignature.returnType, ZR_VALUE_TYPE_OBJECT);
        ZrCore_Array_Construct(&resolvedSignature.parameterTypes);
        ZrCore_Array_Construct(&resolvedSignature.parameterPassingModes);
        diagnostic[0] = '\0';
        signatureStatus = resolve_generic_member_call_signature_detailed(cs,
                                                                         shapeMember,
                                                                         &inferredCallNode->data.functionCall,
                                                                         &resolvedSignature,
                                                                         diagnostic,
                                                                         sizeof(diagnostic));
        TEST_ASSERT_EQUAL_INT(ZR_GENERIC_CALL_RESOLVE_OK, signatureStatus);
        TEST_ASSERT_EQUAL_UINT32(1, (TZrUInt32)resolvedSignature.parameterTypes.length);
        TEST_ASSERT_NOT_NULL(((SZrInferredType *)ZrCore_Array_Get(&resolvedSignature.parameterTypes, 0))->typeName);
        TEST_ASSERT_EQUAL_STRING("Matrix<int, 4>",
                                 ZrCore_String_GetNativeString(((SZrInferredType *)ZrCore_Array_Get(
                                         &resolvedSignature.parameterTypes,
                                         0))->typeName));
        {
            SZrInferredType *resolvedParameter =
                    (SZrInferredType *)ZrCore_Array_Get(&resolvedSignature.parameterTypes, 0);
            SZrInferredType *resolvedConstArgument =
                    resolvedParameter != ZR_NULL
                            ? (SZrInferredType *)ZrCore_Array_Get(
                                      &resolvedParameter->elementTypes,
                                      1U)
                            : ZR_NULL;
            TEST_ASSERT_NOT_NULL(resolvedConstArgument);
            TEST_ASSERT_EQUAL_INT(
                    ZR_INFERRED_GENERIC_ARGUMENT_CONST_INT,
                    resolvedConstArgument->genericArgumentKind);
            TEST_ASSERT_EQUAL_INT64(4, resolvedConstArgument->genericConstIntValue);
        }
        TEST_ASSERT_NOT_NULL(resolvedSignature.returnType.typeName);
        TEST_ASSERT_EQUAL_STRING("Matrix<int, 4>",
                                 ZrCore_String_GetNativeString(resolvedSignature.returnType.typeName));
        {
            SZrInferredType *resolvedReturnConstArgument =
                    (SZrInferredType *)ZrCore_Array_Get(
                            &resolvedSignature.returnType.elementTypes,
                            1U);
            TEST_ASSERT_NOT_NULL(resolvedReturnConstArgument);
            TEST_ASSERT_EQUAL_INT(
                    ZR_INFERRED_GENERIC_ARGUMENT_CONST_INT,
                    resolvedReturnConstArgument->genericArgumentKind);
            TEST_ASSERT_EQUAL_INT64(4, resolvedReturnConstArgument->genericConstIntValue);
        }
        free_resolved_call_signature(state, &resolvedSignature);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, inferredExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Matrix<int, 4>", ZrCore_String_GetNativeString(result.typeName));
        ZrParser_InferredType_Free(state, &result);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, explicitExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Matrix<int, 4>", ZrCore_String_GetNativeString(result.typeName));
        ZrParser_InferredType_Free(state, &result);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_const_generic_method_reports_const_argument_kind_mismatch(void) {
    SZrTestTimer timer = {0};
    const char *testSummary =
            "Type Inference - Source Const Generic Method Reports Const Argument Kind Mismatch";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "class Matrix<T, const N: int> { }\n"
                "class Box<T> {\n"
                "    fn shape<const N: int>(value: Matrix<T, N>): Matrix<T, N> { return value; }\n"
                "}\n"
                "var box = new Box<int>();\n"
                "var m = new Matrix<int, 4>();\n"
                "box.shape<string>(m);";
        SZrString *sourceName = ZrCore_String_Create(state, "source_const_generic_method_kind_diag_test.zr", 44);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(5, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[2]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[3]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[4]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Generic method 'shape': generic argument 'N' expects a compile-time integer"));
        ZrParser_InferredType_Free(state, &result);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_parameter_passing_mode_in_rejects_reassignment(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - in Parameter Rejects Reassignment";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "fn consume(value: in int): void {\n"
                "    value = 1;\n"
                "}\n";
        SZrString *sourceName = ZrCore_String_Create(state, "passing_mode_in_reassign_test.zr", 31);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(1, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Cannot assign to const parameter 'value'"));

        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_parameter_passing_modes_out_and_ref_require_assignable_arguments(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - out And ref Require Assignable Arguments";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "fn fill(value: out int): void {\n"
                "    value = 1;\n"
                "}\n"
                "fn swap(value: ref int): void {\n"
                "}\n"
                "fill(out 1);\n"
                "swap(ref 1);\n";
        SZrString *sourceName = ZrCore_String_Create(state, "passing_mode_lvalue_call_test.zr", 33);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(4, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);

        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[2]);
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "out argument must be an assignable storage location"));

        cs->hasError = ZR_FALSE;
        cs->errorMessage = ZR_NULL;
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[3]);
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "ref argument must be an assignable storage location"));

        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_out_parameter_requires_definite_assignment_on_all_paths(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - out Parameter Requires Definite Assignment";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "fn maybeAssign(value: out int, flag: bool): void {\n"
                "    if (flag) {\n"
                "        value = 1;\n"
                "    }\n"
                "}\n";
        SZrString *sourceName = ZrCore_String_Create(state, "out_parameter_definite_assignment_test.zr", 40);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(1, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "out parameter 'value' must be assigned on every normal return path"));

        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_generic_interface_registration_preserves_variance_and_rejects_construction(void) {
    SZrTestTimer timer = {0};
    const char *testSummary =
            "Type Inference - Source Generic Interface Registration Preserves Variance And Rejects Construction";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "interface IProducer<out T> { fn next(): T; }\n"
                "new IProducer<int>();";
        SZrString *sourceName = ZrCore_String_Create(state, "source_generic_interface_type_test.zr", 37);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        const SZrTypePrototypeInfo *openPrototype;
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        openPrototype = find_test_type_prototype(cs, "IProducer");
        TEST_ASSERT_NOT_NULL(openPrototype);
        TEST_ASSERT_EQUAL_INT(ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE, openPrototype->type);
        TEST_ASSERT_EQUAL_UINT32(1, (TZrUInt32)openPrototype->genericParameters.length);
        TEST_ASSERT_FALSE(openPrototype->allowValueConstruction);
        TEST_ASSERT_FALSE(openPrototype->allowBoxedConstruction);
        {
            const SZrTypeGenericParameterInfo *genericInfo =
                    (const SZrTypeGenericParameterInfo *)ZrCore_Array_Get((SZrArray *)&openPrototype->genericParameters,
                                                                          0);
            TEST_ASSERT_NOT_NULL(genericInfo);
            TEST_ASSERT_EQUAL_INT(ZR_GENERIC_VARIANCE_OUT, genericInfo->variance);
        }

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Interfaces cannot be constructed"));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_interface_members_flow_through_inheritance_chain(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Interface Members Flow Through Inheritance Chain";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "interface Readable { fn read(): int; }\n"
                "interface StreamReadable : Readable { fn available(): int; }\n"
                "class Device : StreamReadable {\n"
                "    fn read(): int { return 1; }\n"
                "    fn available(): int { return 2; }\n"
                "}\n"
                "var device: Device = null;\n"
                "device.read();";
        SZrString *sourceName = ZrCore_String_Create(state, "source_interface_chain_type_test.zr", 36);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(5, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[2]);
        TEST_ASSERT_FALSE(cs->hasError);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[3]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[4]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_generic_constraint_accepts_source_interface_implementation(void) {
    SZrTestTimer timer = {0};
    const char *testSummary =
            "Type Inference - Source Generic Constraint Accepts Source Interface Implementation";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "interface Readable { fn read(): int; }\n"
                "class Device : Readable { fn read(): int { return 1; } }\n"
                "class Box<T> where T: Readable { var value: T; }\n"
                "new Box<Device>();";
        SZrString *sourceName = ZrCore_String_Create(state, "source_generic_constraint_accept_test.zr", 40);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(4, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[2]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[3]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Box<Device>", ZrCore_String_GetNativeString(result.typeName));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_generic_constraint_mismatch_rejects_non_implementing_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary =
            "Type Inference - Source Generic Constraint Mismatch Rejects Non Implementing Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "interface Readable { fn read(): int; }\n"
                "class Box<T> where T: Readable { var value: T; }\n"
                "new Box<int>();";
        SZrString *sourceName = ZrCore_String_Create(state, "source_generic_constraint_reject_test.zr", 40);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(3, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[2]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "does not satisfy constraint"));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_generic_inheritance_substitutes_closed_base_member_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary =
            "Type Inference - Source Generic Inheritance Substitutes Closed Base Member Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "class Base<T> { pub var value: T; }\n"
                "class Derived<T> : Base<T> { }\n"
                "var derived = new Derived<int>();\n"
                "derived.value;\n"
                "new Derived<int>().value;";
        SZrString *sourceName = ZrCore_String_Create(state, "source_generic_inheritance_type_test.zr", 40);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        const SZrTypePrototypeInfo *closedPrototype;
        SZrAstNode *variableExpr = ZR_NULL;
        SZrAstNode *temporaryExpr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(5, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[2]);
        TEST_ASSERT_FALSE(cs->hasError);

        variableExpr = ast->data.script.statements->nodes[3]->data.expressionStatement.expr;
        temporaryExpr = ast->data.script.statements->nodes[4]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(variableExpr);
        TEST_ASSERT_NOT_NULL(temporaryExpr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, variableExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);
        ZrParser_InferredType_Free(state, &result);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, temporaryExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);

        closedPrototype = find_test_type_prototype(cs, "Derived<int>");
        TEST_ASSERT_NOT_NULL(closedPrototype);
        TEST_ASSERT_TRUE(closedPrototype->inherits.length >= 1);
        {
            const SZrString *inheritName =
                    *(const SZrString **)ZrCore_Array_Get((SZrArray *)&closedPrototype->inherits, 0);
            TEST_ASSERT_NOT_NULL(inheritName);
            TEST_ASSERT_EQUAL_STRING("Base<int>", ZrCore_String_GetNativeString(inheritName));
        }

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_class_and_struct_constraints_are_enforced(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Class And Struct Constraints Are Enforced";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "class RefType { }\n"
                "struct ValueType { }\n"
                "class NeedClass<T> where T: class { var value: T; }\n"
                "class NeedStruct<T> where T: struct { var value: T; }\n"
                "new NeedClass<RefType>();\n"
                "new NeedStruct<ValueType>();\n"
                "new NeedClass<ValueType>();";
        SZrString *sourceName = ZrCore_String_Create(state, "source_kind_constraint_test.zr", 30);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *successExpr1 = ZR_NULL;
        SZrAstNode *successExpr2 = ZR_NULL;
        SZrAstNode *failureExpr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(7, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[2]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[3]);
        TEST_ASSERT_FALSE(cs->hasError);

        successExpr1 = ast->data.script.statements->nodes[4]->data.expressionStatement.expr;
        successExpr2 = ast->data.script.statements->nodes[5]->data.expressionStatement.expr;
        failureExpr = ast->data.script.statements->nodes[6]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(successExpr1);
        TEST_ASSERT_NOT_NULL(successExpr2);
        TEST_ASSERT_NOT_NULL(failureExpr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, successExpr1, &result));
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("NeedClass<RefType>", ZrCore_String_GetNativeString(result.typeName));
        ZrParser_InferredType_Free(state, &result);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, successExpr2, &result));
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("NeedStruct<ValueType>", ZrCore_String_GetNativeString(result.typeName));
        ZrParser_InferredType_Free(state, &result);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, failureExpr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "class constraint"));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_owner_constraint_is_enforced(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Owner Constraint Is Enforced";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "resource class Resource { }\n"
                "fn requireOwner<T>(): int where T: owner { return 1; }\n"
                "requireOwner<Unique<Resource>>();\n"
                "requireOwner<Resource>();";
        SZrString *sourceName = ZrCore_String_Create(state, "source_owner_constraint_test.zr", 31);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *successExpr = ZR_NULL;
        SZrAstNode *failureExpr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(4, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);
        successExpr = ast->data.script.statements->nodes[2]->data.expressionStatement.expr;
        failureExpr = ast->data.script.statements->nodes[3]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(successExpr);
        TEST_ASSERT_NOT_NULL(failureExpr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, successExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);
        ZrParser_InferredType_Free(state, &result);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, failureExpr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "owner constraint"));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_specific_owner_constraints_are_enforced(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Specific Owner Constraints Are Enforced";

    typedef struct SZrSpecificOwnerConstraintCase {
        const char *sourceName;
        const char *source;
        const char *diagnosticNeedle;
    } SZrSpecificOwnerConstraintCase;

    const SZrSpecificOwnerConstraintCase cases[] = {
        {
                "source_unique_constraint_test.zr",
                "resource class Resource { }\n"
                "fn requireUnique<T>(): int where T: unique { return 1; }\n"
                "requireUnique<Unique<Resource>>();\n"
                "requireUnique<Shared<Resource>>();",
                "unique ownership constraint",
        },
        {
                "source_shared_constraint_test.zr",
                "resource class Resource { }\n"
                "fn requireShared<T>(): int where T: shared { return 1; }\n"
                "requireShared<Shared<Resource>>();\n"
                "requireShared<Unique<Resource>>();",
                "shared ownership constraint",
        },
        {
                "source_weak_constraint_test.zr",
                "resource class Resource { }\n"
                "fn requireWeak<T>(): int where T: weak { return 1; }\n"
                "requireWeak<Weak<Resource>>();\n"
                "requireWeak<Shared<Resource>>();",
                "weak ownership constraint",
        },
    };

    TEST_START(testSummary);
    timer.startTime = clock();

    for (TZrSize caseIndex = 0; caseIndex < sizeof(cases) / sizeof(cases[0]); caseIndex++) {
        const SZrSpecificOwnerConstraintCase *testCase = &cases[caseIndex];
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        SZrString *sourceName = ZrCore_String_Create(state,
                                                     (TZrNativeString)testCase->sourceName,
                                                     strlen(testCase->sourceName));
        SZrAstNode *ast = ZrParser_Parse(state, testCase->source, strlen(testCase->source), sourceName);
        SZrAstNode *successExpr = ZR_NULL;
        SZrAstNode *failureExpr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(4, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        compile_test_top_level_statement(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);
        successExpr = ast->data.script.statements->nodes[2]->data.expressionStatement.expr;
        failureExpr = ast->data.script.statements->nodes[3]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(successExpr);
        TEST_ASSERT_NOT_NULL(failureExpr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, successExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);
        ZrParser_InferredType_Free(state, &result);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, failureExpr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, testCase->diagnosticNeedle));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_import_function_call_uses_exported_signature(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Import Function Call Uses Exported Signature";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *moduleSource = "fn add(lhs: int, rhs: int): int { return lhs + rhs; }";
        const char *source = "let calc = import(\"calc\"); calc.add(1, 2);";
        SZrString *sourceName = ZrCore_String_Create(state, "source_import_signature_type_test.zr", 36);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        install_import_test_fixture(state,
                                    "calc",
                                    (const TZrByte *)moduleSource,
                                    strlen(moduleSource),
                                    ZR_FALSE);
        TEST_ASSERT_NOT_NULL(ast);
        cs->scriptAst = ast;
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        state->global->sourceLoader = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_import_function_member_preserves_metadata_signature_identity(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Import Function Member Preserves Metadata Signature Identity";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *moduleSource = "fn add(lhs: int, rhs: int): int { return lhs + rhs; }";
        const char *source = "let calc = import(\"calc\");";
        SZrString *sourceName = ZrCore_String_Create(state, "source_import_signature_identity_test.zr", 40);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        const SZrTypePrototypeInfo *modulePrototype;
        const SZrTypeMemberInfo *addMember;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        install_import_test_fixture(state,
                                    "calc",
                                    (const TZrByte *)moduleSource,
                                    strlen(moduleSource),
                                    ZR_FALSE);
        TEST_ASSERT_NOT_NULL(ast);
        cs->scriptAst = ast;
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(1, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        modulePrototype = find_test_type_prototype(cs, "calc");
        TEST_ASSERT_NOT_NULL(modulePrototype);
        addMember = find_test_type_member(modulePrototype, "add");
        TEST_ASSERT_NOT_NULL(addMember);
        TEST_ASSERT_EQUAL_UINT32(ZR_METADATA_TABLE_MEMBER_DEF,
                                 ZR_METADATA_TOKEN_TABLE(addMember->metadataToken));
        TEST_ASSERT_EQUAL_UINT32(ZR_METADATA_TABLE_SIGNATURE,
                                 ZR_METADATA_TOKEN_TABLE(addMember->signatureToken));
        TEST_ASSERT_TRUE(addMember->signatureBlobLength > 0);
        TEST_ASSERT_TRUE(addMember->signatureHash != 0);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        state->global->sourceLoader = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_import_keeps_same_name_signature_candidates(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Import Keeps Same Name Signature Candidates";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *moduleSource =
                "fn pick(value: int): int { return value; }\n"
                "fn pick(value: float): bool { return true; }\n";
        const char *source = "let calc = import(\"calc\"); calc.pick(1.5);";
        SZrString *sourceName = ZrCore_String_Create(state,
                                                     "source_import_overload_signature_test.zr",
                                                     strlen("source_import_overload_signature_test.zr"));
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        const SZrTypePrototypeInfo *modulePrototype;
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        install_import_test_fixture(state,
                                    "calc",
                                    (const TZrByte *)moduleSource,
                                    strlen(moduleSource),
                                    ZR_FALSE);
        TEST_ASSERT_NOT_NULL(ast);
        cs->scriptAst = ast;
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        modulePrototype = find_test_type_prototype(cs, "calc");
        TEST_ASSERT_NOT_NULL(modulePrototype);
        TEST_ASSERT_EQUAL_UINT32(2, count_test_type_members(modulePrototype, "pick"));

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_BOOL, result.baseType);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        state->global->sourceLoader = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_import_function_call_rejects_argument_mismatch(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Import Function Call Rejects Argument Mismatch";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *moduleSource = "fn add(lhs: int, rhs: int): int { return lhs + rhs; }";
        const char *source = "let calc = import(\"calc\"); calc.add(1, 2.0);";
        SZrString *sourceName = ZrCore_String_Create(state, "source_import_signature_fail_test.zr", 36);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        const SZrStructuredDiagnosticFix *fix;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        install_import_test_fixture(state,
                                    "calc",
                                    (const TZrByte *)moduleSource,
                                    strlen(moduleSource),
                                    ZR_FALSE);
        TEST_ASSERT_NOT_NULL(ast);
        cs->scriptAst = ast;
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Expected 'int' but found 'float'"));
        TEST_ASSERT_TRUE(cs->hasStructuredError);
        TEST_ASSERT_EQUAL_UINT32(2011, cs->structuredError.descriptorId);
        TEST_ASSERT_TRUE(cs->structuredError.fixes.isValid);
        TEST_ASSERT_EQUAL_UINT32(1, (TZrUInt32)cs->structuredError.fixes.length);
        fix = (const SZrStructuredDiagnosticFix *)ZrCore_Array_Get(
                &cs->structuredError.fixes,
                0);
        TEST_ASSERT_NOT_NULL(fix);
        TEST_ASSERT_EQUAL_INT(ZR_DIAGNOSTIC_FIX_HAS_PLACEHOLDERS, fix->applicability);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        state->global->sourceLoader = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_import_member_chain_uses_returned_prototype_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Import Member Chain Uses Returned Prototype Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *moduleSource =
                "class Pair { var left: int; var right: int; }\n"
                "fn makePair(): Pair { return new Pair(); }";
        const char *source = "let shapes = import(\"shapes\"); shapes.makePair().left;";
        SZrString *sourceName = ZrCore_String_Create(state, "source_import_member_chain_type_test.zr", 38);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        install_import_test_fixture(state,
                                    "shapes",
                                    (const TZrByte *)moduleSource,
                                    strlen(moduleSource),
                                    ZR_FALSE);
        TEST_ASSERT_NOT_NULL(ast);
        cs->scriptAst = ast;
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        state->global->sourceLoader = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_destructured_native_type_import_allows_unqualified_generic_usage(void) {
    SZrTestTimer timer = {0};
    const char *testSummary =
            "Type Inference - Destructured Native Type Import Allows Unqualified Generic Usage";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let {Pair} = import(\"zr.container\");"
                "var pair: Pair<int,float> = new Pair<int,float>(1, 2.0);"
                "pair.first;";
        SZrString *sourceName = ZrCore_String_Create(state, "destructured_native_pair_import_type_test.zr", 45);
        SZrString *leftName = create_test_string(state, "first");
        SZrString *pairName = create_test_string(state, "pair");
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrTypePrototypeInfo *pairPrototype = ZR_NULL;
        SZrTypeMemberInfo *leftMember = ZR_NULL;
        SZrInferredType pairType;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_NOT_NULL(leftName);
        TEST_ASSERT_NOT_NULL(pairName);
        cs->scriptAst = ast;
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(3, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);

        ZrParser_InferredType_Init(state, &pairType, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_LookupVariable(state, cs->typeEnv, pairName, &pairType));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, pairType.baseType);
        TEST_ASSERT_NOT_NULL(pairType.typeName);
        TEST_ASSERT_EQUAL_STRING("Pair<int, float>", ZrCore_String_GetNativeString(pairType.typeName));
        TEST_ASSERT_EQUAL_UINT32(2, (TZrUInt32)pairType.elementTypes.length);

        pairPrototype = find_compiler_type_prototype_inference(cs, pairType.typeName);
        TEST_ASSERT_NOT_NULL(pairPrototype);

        for (TZrSize memberIndex = 0; memberIndex < pairPrototype->members.length; memberIndex++) {
            SZrTypeMemberInfo *candidate =
                    (SZrTypeMemberInfo *)ZrCore_Array_Get(&pairPrototype->members, memberIndex);
            if (candidate != ZR_NULL &&
                candidate->name != ZR_NULL &&
                ZrCore_String_Equal(candidate->name, leftName)) {
                leftMember = candidate;
                break;
            }
        }
        TEST_ASSERT_NOT_NULL(leftMember);
        TEST_ASSERT_NOT_NULL(leftMember->fieldTypeName);
        TEST_ASSERT_EQUAL_STRING("int", ZrCore_String_GetNativeString(leftMember->fieldTypeName));

        ZrParser_InferredType_Free(state, &pairType);

        expr = ast->data.script.statements->nodes[2]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_destructured_native_type_import_registers_closed_variable_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary =
            "Type Inference - Destructured Native Type Import Registers Closed Variable Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let {Pair} = import(\"zr.container\");"
                "var pair: Pair<int,float> = new Pair<int,float>(1, 2.0);";
        SZrString *sourceName = ZrCore_String_Create(state, "destructured_native_pair_import_variable_type_test.zr", 54);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrString *pairName = create_test_string(state, "pair");
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_NOT_NULL(pairName);
        cs->scriptAst = ast;
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_LookupVariable(state, cs->typeEnv, pairName, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Pair<int, float>", ZrCore_String_GetNativeString(result.typeName));
        TEST_ASSERT_EQUAL_UINT32(2, (TZrUInt32)result.elementTypes.length);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_qualified_native_type_annotation_accepts_matching_destructured_generic_instance(void) {
    SZrTestTimer timer = {0};
    const char *testSummary =
            "Type Inference - Qualified Native Type Annotation Accepts Matching Destructured Generic Instance";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        const char *source =
                "let container = import(\"zr.container\");\n"
                "let {Pair} = import(\"zr.container\");\n"
                "var pair1: container.Pair<int, float> = new container.Pair<int, float>(1, 2.0);\n"
                "var pair2: Pair<int, float> = new Pair<int, float>(1, 2.0);\n"
                "return pair1.first + <int> pair2.first;\n";
        SZrString *sourceName =
                ZrCore_String_Create(state,
                                     "qualified_native_type_annotation_pair_import_test.zr",
                                     53);
        SZrFunction *entryFunction = ZR_NULL;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(sourceName);

        entryFunction = ZrParser_Source_Compile(state, source, strlen(source), sourceName);
        TEST_ASSERT_NOT_NULL(entryFunction);

        ZrCore_Function_Free(state, entryFunction);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_import_requires_explicit_binding_for_unqualified_generic_type_annotation(void) {
    SZrTestTimer timer = {0};
    const char *testSummary =
            "Type Inference - Native Import Requires Explicit Binding For Unqualified Generic Type Annotation";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let container = import(\"zr.container\");"
                "var pair: Pair<int,float> = new Pair<int,float>(1, 2.0);";
        SZrString *sourceName = ZrCore_String_Create(state, "native_pair_requires_explicit_binding_type_test.zr", 51);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        cs->scriptAst = ast;
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "explicit"));

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_import_requires_explicit_binding_for_unqualified_generic_construct_target(void) {
    SZrTestTimer timer = {0};
    const char *testSummary =
            "Type Inference - Native Import Requires Explicit Binding For Unqualified Generic Construct Target";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let container = import(\"zr.container\");"
                "new Pair<int,float>(1, 2.0);";
        SZrString *sourceName =
                ZrCore_String_Create(state, "native_pair_requires_explicit_binding_construct_test.zr", 56);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        cs->scriptAst = ast;
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "explicit"));

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_destructured_native_type_import_rejects_second_pair_declaration(void) {
    SZrTestTimer timer = {0};
    const char *testSummary =
            "Type Inference - Destructured Native Type Import Rejects Second Pair Declaration";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let {Pair} = import(\"zr.container\");"
                "struct Pair { var left: int; var right: int; }";
        SZrString *sourceName = ZrCore_String_Create(state, "destructured_native_pair_collision_test.zr", 41);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        cs->scriptAst = ast;
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        if (!cs->hasError) {
            compile_test_top_level_statement(cs, ast->data.script.statements->nodes[1]);
        }

        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Pair"));
        TEST_ASSERT_TRUE(strstr(cs->errorMessage, "already") != ZR_NULL ||
                         strstr(cs->errorMessage, "duplicate") != ZR_NULL);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_import_array_assignment_rejects_incompatible_value(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Import Array Assignment Rejects Incompatible Value";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *moduleSource = "pub var numbers = [1, 2, 3];";
        const char *source = "let data = import(\"data\"); data.numbers[0] = 1.5;";
        SZrString *sourceName = ZrCore_String_Create(state, "source_import_array_assign_type_test.zr", 39);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        install_import_test_fixture(state,
                                    "data",
                                    (const TZrByte *)moduleSource,
                                    strlen(moduleSource),
                                    ZR_FALSE);
        TEST_ASSERT_NOT_NULL(ast);
        cs->scriptAst = ast;
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Expected 'int' but found 'float'"));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        state->global->sourceLoader = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_source_import_array_preserves_iterable_protocol(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Source Import Array Preserves Iterable Protocol";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *moduleSource = "pub var numbers: int[3] = [1, 2, 3];";
        const char *source = "let data = import(\"data\"); data.numbers;";
        SZrString *sourceName = ZrCore_String_CreateFromNative(state, "source_import_array_iterable_test.zr");
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expression;
        SZrInferredType result;
        SZrInferredType elementType;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        install_import_test_fixture(state,
                                    "data",
                                    (const TZrByte *)moduleSource,
                                    strlen(moduleSource),
                                    ZR_FALSE);
        TEST_ASSERT_NOT_NULL(ast);
        cs->scriptAst = ast;
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expression = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expression);
        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        ZrParser_InferredType_Init(state, &elementType, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expression, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_ARRAY, result.baseType);
        TEST_ASSERT_TRUE((result.protocolMask & ZR_PROTOCOL_BIT(ZR_PROTOCOL_ID_ITERABLE)) != 0);
        TEST_ASSERT_TRUE(bind_foreach_element_type_from_inferred_iterable(cs, &result, &elementType));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, elementType.baseType);

        ZrParser_InferredType_Free(state, &elementType);
        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        state->global->sourceLoader = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_binary_import_function_call_uses_exported_signature(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Binary Import Function Call Uses Exported Signature";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *moduleSource = "fn add(lhs: int, rhs: int): int { return lhs + rhs; }";
        const char *source = "let calc = import(\"calc\"); calc.add(1, 2);";
        const char *binaryPath = "test_type_inference_import_fixture.zro";
        TZrByte *binaryBytes = ZR_NULL;
        TZrSize binaryLength = 0;
        SZrString *sourceName = ZrCore_String_Create(state, "binary_import_signature_type_test.zr", 36);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        ZrParser_ToGlobalState_Register(state);
        binaryBytes = build_binary_import_fixture(state, moduleSource, binaryPath, &binaryLength);
        TEST_ASSERT_NOT_NULL(binaryBytes);
        install_import_test_fixture(state, "calc", binaryBytes, binaryLength, ZR_TRUE);
        TEST_ASSERT_NOT_NULL(ast);
        cs->scriptAst = ast;
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        state->global->sourceLoader = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        free(binaryBytes);
        remove(binaryPath);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_binary_import_function_member_preserves_metadata_signature_identity(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Binary Import Function Member Preserves Metadata Signature Identity";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *moduleSource = "fn add(lhs: int, rhs: int): int { return lhs + rhs; }";
        const char *source = "let calc = import(\"calc\");";
        const char *binaryPath = "test_type_inference_import_signature_identity.zro";
        TZrByte *binaryBytes = ZR_NULL;
        TZrSize binaryLength = 0;
        SZrString *sourceName = ZrCore_String_Create(state, "binary_import_signature_identity_test.zr", 40);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        const SZrTypePrototypeInfo *modulePrototype;
        const SZrTypeMemberInfo *addMember;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        ZrParser_ToGlobalState_Register(state);
        binaryBytes = build_binary_import_fixture(state, moduleSource, binaryPath, &binaryLength);
        TEST_ASSERT_NOT_NULL(binaryBytes);
        install_import_test_fixture(state, "calc", binaryBytes, binaryLength, ZR_TRUE);
        TEST_ASSERT_NOT_NULL(ast);
        cs->scriptAst = ast;
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(1, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        modulePrototype = find_test_type_prototype(cs, "calc");
        TEST_ASSERT_NOT_NULL(modulePrototype);
        addMember = find_test_type_member(modulePrototype, "add");
        TEST_ASSERT_NOT_NULL(addMember);
        TEST_ASSERT_EQUAL_UINT32(ZR_METADATA_TABLE_MEMBER_DEF,
                                 ZR_METADATA_TOKEN_TABLE(addMember->metadataToken));
        TEST_ASSERT_EQUAL_UINT32(ZR_METADATA_TABLE_SIGNATURE,
                                 ZR_METADATA_TOKEN_TABLE(addMember->signatureToken));
        TEST_ASSERT_TRUE(addMember->signatureBlobLength > 0);
        TEST_ASSERT_TRUE(addMember->signatureHash != 0);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        state->global->sourceLoader = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        free(binaryBytes);
        remove(binaryPath);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_binary_import_keeps_same_name_signature_candidates(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Binary Import Keeps Same Name Signature Candidates";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *moduleSource =
                "fn pick(value: int): int { return value; }\n"
                "fn pick(value: float): bool { return true; }\n";
        const char *source = "let calc = import(\"calc\"); calc.pick(1.5);";
        const char *binaryPath = "test_type_inference_import_overload_signature.zro";
        TZrByte *binaryBytes = ZR_NULL;
        TZrSize binaryLength = 0;
        SZrString *sourceName = ZrCore_String_Create(state,
                                                     "binary_import_overload_signature_test.zr",
                                                     strlen("binary_import_overload_signature_test.zr"));
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        const SZrTypePrototypeInfo *modulePrototype;
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        ZrParser_ToGlobalState_Register(state);
        binaryBytes = build_binary_import_fixture(state, moduleSource, binaryPath, &binaryLength);
        TEST_ASSERT_NOT_NULL(binaryBytes);
        install_import_test_fixture(state, "calc", binaryBytes, binaryLength, ZR_TRUE);
        TEST_ASSERT_NOT_NULL(ast);
        cs->scriptAst = ast;
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        modulePrototype = find_test_type_prototype(cs, "calc");
        TEST_ASSERT_NOT_NULL(modulePrototype);
        TEST_ASSERT_EQUAL_UINT32(2, count_test_type_members(modulePrototype, "pick"));

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_BOOL, result.baseType);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        state->global->sourceLoader = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        free(binaryBytes);
        remove(binaryPath);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_binary_import_function_call_rejects_argument_mismatch(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Binary Import Function Call Rejects Argument Mismatch";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *moduleSource = "fn add(lhs: int, rhs: int): int { return lhs + rhs; }";
        const char *source = "let calc = import(\"calc\"); calc.add(1, 2.0);";
        const char *binaryPath = "test_type_inference_import_fixture_fail.zro";
        TZrByte *binaryBytes = ZR_NULL;
        TZrSize binaryLength = 0;
        SZrString *sourceName = ZrCore_String_Create(state, "binary_import_signature_fail_test.zr", 36);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        ZrParser_ToGlobalState_Register(state);
        binaryBytes = build_binary_import_fixture(state, moduleSource, binaryPath, &binaryLength);
        TEST_ASSERT_NOT_NULL(binaryBytes);
        install_import_test_fixture(state, "calc", binaryBytes, binaryLength, ZR_TRUE);
        TEST_ASSERT_NOT_NULL(ast);
        cs->scriptAst = ast;
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Expected 'int' but found 'float'"));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        state->global->sourceLoader = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        free(binaryBytes);
        remove(binaryPath);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static SZrFileRange type_inference_query_position(
        SZrString *sourceName,
        TZrSize offset) {
    SZrFileRange position;

    memset(&position, 0, sizeof(position));
    position.start.offset = offset;
    position.end.offset = offset;
    position.source = sourceName;
    return position;
}

static void test_type_inference_native_generic_receiver_call_publishes_closed_contract(void) {
    SZrTestTimer timer = {0};
    const char *testSummary =
            "Type Inference - Native Generic Receiver Call Publishes Closed Contract";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let probe = import(\"probe.native_shapes\");\n"
                "var device = new probe.NativeDevice();\n"
                "var inferred = device.echo(1);\n"
                "var explicit = device.echo<string>(\"value\");\n"
                "var unavailable = device.namelessEcho(1);\n";
        const char *inferredCall = strstr(source, "device.echo(1)");
        const char *explicitCall = strstr(source, "device.echo<string>");
        const char *unavailableCall = strstr(source, "device.namelessEcho(1)");
        SZrString *sourceName = ZrCore_String_Create(
                state, "native_generic_receiver_query_test.zr", 37);
        SZrAstNode *ast;
        SZrParserSemanticCallQuery query;
        SZrFileRange position;
        TZrChar typeLabel[128];
        TZrChar callLabel[192];

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(sourceName);
        TEST_ASSERT_NOT_NULL(inferredCall);
        TEST_ASSERT_NOT_NULL(explicitCall);
        TEST_ASSERT_NOT_NULL(unavailableCall);
        TEST_ASSERT_TRUE(register_probe_native_module(state));
        ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        TEST_ASSERT_NOT_NULL(ast);

        cs->suppressErrorOutput = ZR_TRUE;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        compile_script(cs, ast);
        TEST_ASSERT_FALSE_MESSAGE(
                cs->hasError,
                cs->errorMessage != ZR_NULL ? cs->errorMessage
                                             : "native generic receiver compile failed");
        TEST_ASSERT_NOT_NULL(cs->semanticContext);

        position = type_inference_query_position(
                sourceName,
                (TZrSize)(inferredCall - source + strlen("device.echo(")));
        TEST_ASSERT_TRUE(ZrParser_SemanticQuery_CallAt(
                cs->semanticContext, position, ZR_NULL, &query));
        TEST_ASSERT_TRUE(ZrParser_CanonicalType_Format(
                cs->semanticContext,
                query.callableTypeId,
                typeLabel,
                sizeof(typeLabel)));
        TEST_ASSERT_EQUAL_STRING("fn(int) -> int", typeLabel);
        TEST_ASSERT_TRUE(ZrParser_SemanticQuery_FormatCall(
                cs->semanticContext, &query, callLabel, sizeof(callLabel)));
        TEST_ASSERT_EQUAL_STRING("fn echo<T>(value: int): int", callLabel);

        position = type_inference_query_position(
                sourceName,
                (TZrSize)(explicitCall - source + strlen("device.echo<string>(")));
        TEST_ASSERT_TRUE(ZrParser_SemanticQuery_CallAt(
                cs->semanticContext, position, ZR_NULL, &query));
        TEST_ASSERT_TRUE(ZrParser_CanonicalType_Format(
                cs->semanticContext,
                query.callableTypeId,
                typeLabel,
                sizeof(typeLabel)));
        TEST_ASSERT_EQUAL_STRING("fn(string) -> string", typeLabel);
        TEST_ASSERT_TRUE(ZrParser_SemanticQuery_FormatCall(
                cs->semanticContext, &query, callLabel, sizeof(callLabel)));
        TEST_ASSERT_EQUAL_STRING("fn echo<T>(value: string): string", callLabel);

        position = type_inference_query_position(
                sourceName,
                (TZrSize)(unavailableCall - source + strlen("device.namelessEcho(")));
        TEST_ASSERT_FALSE(ZrParser_SemanticQuery_CallAt(
                cs->semanticContext, position, ZR_NULL, &query));

        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_binary_import_generic_function_publishes_closed_contract(void) {
    SZrTestTimer timer = {0};
    const char *testSummary =
            "Type Inference - Binary Import Generic Function Publishes Closed Contract";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *moduleSource = "fn identity<T>(value: T): T { return value; }";
        const char *source =
                "let generic = import(\"generic\");\n"
                "var inferred = generic.identity(1);\n"
                "var explicit = generic.identity<string>(\"text\");\n";
        const char *binaryPath = "test_type_inference_import_generic_contract.zro";
        const char *inferredCall = strstr(source, "generic.identity(1)");
        const char *explicitCall = strstr(source, "generic.identity<string>");
        TZrByte *binaryBytes = ZR_NULL;
        TZrSize binaryLength = 0;
        SZrString *sourceName = ZrCore_String_Create(
                state, "binary_import_generic_contract_test.zr", 39);
        SZrAstNode *ast;
        SZrParserSemanticCallQuery inferredQuery;
        SZrParserSemanticCallQuery explicitQuery;
        SZrFileRange position;
        TZrChar callLabel[192];

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(sourceName);
        TEST_ASSERT_NOT_NULL(inferredCall);
        TEST_ASSERT_NOT_NULL(explicitCall);
        ZrParser_ToGlobalState_Register(state);
        binaryBytes = build_binary_import_fixture(state, moduleSource, binaryPath, &binaryLength);
        TEST_ASSERT_NOT_NULL(binaryBytes);
        install_import_test_fixture(state, "generic", binaryBytes, binaryLength, ZR_TRUE);
        ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        TEST_ASSERT_NOT_NULL(ast);

        cs->suppressErrorOutput = ZR_TRUE;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        compile_script(cs, ast);
        TEST_ASSERT_FALSE_MESSAGE(
                cs->hasError,
                cs->errorMessage != ZR_NULL ? cs->errorMessage
                                             : "binary generic import compile failed");
        TEST_ASSERT_NOT_NULL(cs->semanticContext);

        position = type_inference_query_position(
                sourceName,
                (TZrSize)(inferredCall - source + strlen("generic.identity(")));
        TEST_ASSERT_TRUE(ZrParser_SemanticQuery_CallAt(
                cs->semanticContext, position, ZR_NULL, &inferredQuery));
        TEST_ASSERT_TRUE(inferredQuery.hasResolvedTarget);
        TEST_ASSERT_TRUE(ZrParser_SemanticQuery_FormatCall(
                cs->semanticContext, &inferredQuery, callLabel, sizeof(callLabel)));
        TEST_ASSERT_EQUAL_STRING("identity<T>(value: int): int", callLabel);

        position = type_inference_query_position(
                sourceName,
                (TZrSize)(explicitCall - source + strlen("generic.identity<string>(")));
        TEST_ASSERT_TRUE(ZrParser_SemanticQuery_CallAt(
                cs->semanticContext, position, ZR_NULL, &explicitQuery));
        TEST_ASSERT_TRUE(explicitQuery.hasResolvedTarget);
        TEST_ASSERT_EQUAL_UINT32(inferredQuery.targetSymbolId, explicitQuery.targetSymbolId);
        TEST_ASSERT_NOT_EQUAL(inferredQuery.callableTypeId, explicitQuery.callableTypeId);
        TEST_ASSERT_EQUAL_UINT32(0, inferredQuery.targetDeclarationRange.start.offset);
        TEST_ASSERT_EQUAL_UINT32(0, explicitQuery.targetDeclarationRange.start.offset);
        TEST_ASSERT_TRUE(ZrParser_SemanticQuery_FormatCall(
                cs->semanticContext, &explicitQuery, callLabel, sizeof(callLabel)));
        TEST_ASSERT_EQUAL_STRING("identity<T>(value: string): string", callLabel);

        ZrParser_Ast_Free(state, ast);
        state->global->sourceLoader = ZR_NULL;
        free(binaryBytes);
        remove(binaryPath);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_method_call_rejects_registered_parameter_mismatch(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Native Method Call Rejects Registered Parameter Mismatch";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let probe = import(\"probe.native_shapes\");"
                "var device = new probe.NativeDevice();"
                "device.configure(\"bad\");";
        SZrString *sourceName = ZrCore_String_Create(state, "native_probe_method_mismatch_test.zr", 36);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_TRUE(register_probe_native_module(state));
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(3, (int)ast->data.script.statements->count);

        cs->scriptAst = ast;
        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[2]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_FALSE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_TRUE(cs->hasError);
        TEST_ASSERT_NOT_NULL(cs->errorMessage);
        TEST_ASSERT_NOT_NULL(strstr(cs->errorMessage, "Expected 'NativeMode' but found 'string'"));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_instance_method_uses_registered_return_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Native Instance Method Uses Registered Return Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let math = import(\"zr.math\");"
                "var v = init math.Vector3(1.0, 2.0, 3.0);"
                "v.length();";
        SZrString *sourceName = ZrCore_String_Create(state, "native_vector3_method_type_test.zr", 34);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(3, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[2]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_DOUBLE, result.baseType);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_struct_field_access_uses_registered_field_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Native Struct Field Access Uses Registered Field Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let system = import(\"zr.system\");"
                "system.vm.state().loadedModuleCount;";
        SZrString *sourceName = ZrCore_String_Create(state, "native_vm_state_field_type_test.zr", 34);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_nested_module_method_call_returns_null(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Native Nested Module Method Call Returns Null";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let system = import(\"zr.system\");"
                "system.console.printLine(\"hello\");";
        SZrString *sourceName = ZrCore_String_Create(state, "native_system_console_type_test.zr", 34);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_NULL, result.baseType);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_fs_info_field_uses_registered_field_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Native Fs Info Field Uses Registered Field Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let system = import(\"zr.system\");"
                "system.fs.getInfo(system.fs.currentDirectory()).modifiedMilliseconds;";
        SZrString *sourceName = ZrCore_String_Create(state, "native_system_fs_info_type_test.zr", 34);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_process_arguments_is_array(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Native Process Arguments Is Array";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let system = import(\"zr.system\");"
                "system.process.arguments;";
        SZrString *sourceName = ZrCore_String_Create(state, "native_system_process_arguments_type_test.zr", 43);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_ARRAY, result.baseType);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_native_vm_loaded_modules_element_field_uses_registered_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Native Vm Loaded Modules Element Field Uses Registered Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let system = import(\"zr.system\");"
                "system.vm.loadedModules()[0].sourcePath;";
        SZrString *sourceName = ZrCore_String_Create(state, "native_vm_loaded_modules_field_type_test.zr", 43);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_STRING, result.baseType);

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_container_dotted_generic_new_returns_closed_registered_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Container Dotted Generic New Returns Closed Registered Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let container = import(\"zr.container\");"
                "new container.Array<int>();";
        SZrString *sourceName = ZrCore_String_Create(state, "container_dotted_generic_new_type_test.zr", 42);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *expr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(2, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);

        expr = ast->data.script.statements->nodes[1]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(expr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, expr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Array<int>", ZrCore_String_GetNativeString(result.typeName));

        ZrParser_InferredType_Free(state, &result);
        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_container_computed_access_uses_registered_meta_types(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Container Computed Access Uses Registered Meta Types";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let container = import(\"zr.container\");"
                "let {Array, Map} = import(\"zr.container\");"
                "var xs: Array<int> = new container.Array<int>();"
                "var map: Map<string,int> = new container.Map<string,int>();"
                "xs[0];"
                "map[\"answer\"];";
        SZrString *sourceName = ZrCore_String_Create(state, "container_computed_access_type_test.zr", 39);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *arrayExpr = ZR_NULL;
        SZrAstNode *mapExpr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(6, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[0]);
        TEST_ASSERT_FALSE(cs->hasError);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[1]);
        TEST_ASSERT_FALSE(cs->hasError);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[2]);
        TEST_ASSERT_FALSE(cs->hasError);
        ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[3]);
        TEST_ASSERT_FALSE(cs->hasError);

        arrayExpr = ast->data.script.statements->nodes[4]->data.expressionStatement.expr;
        mapExpr = ast->data.script.statements->nodes[5]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(arrayExpr);
        TEST_ASSERT_NOT_NULL(mapExpr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, arrayExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);
        ZrParser_InferredType_Free(state, &result);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, mapExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT64, result.baseType);
        ZrParser_InferredType_Free(state, &result);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_ffi_pointer_helpers_propagate_registered_pointer_types(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - FFI Pointer Helpers Propagate Registered Pointer Types";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let ffi = import(\"zr.ffi\");"
                "var buffer = ffi.BufferHandle.allocate(8);"
                "var bytePtr = buffer.pin();"
                "var typedPtr = bytePtr.as({ kind: \"pointer\", to: \"i32\", direction: \"inout\" });"
                "var direct: ffi.Ptr<u8> = bytePtr;"
                "bytePtr;"
                "typedPtr;"
                "direct;"
                "typedPtr.read(\"i32\");";
        SZrString *sourceName = ZrCore_String_Create(state, "ffi_pointer_helper_type_test.zr", 31);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *bytePtrExpr = ZR_NULL;
        SZrAstNode *typedPtrExpr = ZR_NULL;
        SZrAstNode *directPtrExpr = ZR_NULL;
        SZrAstNode *readExpr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(9, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        for (TZrSize index = 0; index < 5; index++) {
            ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[index]);
            TEST_ASSERT_FALSE(cs->hasError);
        }

        bytePtrExpr = ast->data.script.statements->nodes[5]->data.expressionStatement.expr;
        typedPtrExpr = ast->data.script.statements->nodes[6]->data.expressionStatement.expr;
        directPtrExpr = ast->data.script.statements->nodes[7]->data.expressionStatement.expr;
        readExpr = ast->data.script.statements->nodes[8]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(bytePtrExpr);
        TEST_ASSERT_NOT_NULL(typedPtrExpr);
        TEST_ASSERT_NOT_NULL(directPtrExpr);
        TEST_ASSERT_NOT_NULL(readExpr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, bytePtrExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Ptr<u8>", ZrCore_String_GetNativeString(result.typeName));
        ZrParser_InferredType_Free(state, &result);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, typedPtrExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Ptr<i32>", ZrCore_String_GetNativeString(result.typeName));
        ZrParser_InferredType_Free(state, &result);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, directPtrExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Ptr<u8>", ZrCore_String_GetNativeString(result.typeName));
        ZrParser_InferredType_Free(state, &result);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, readExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT32, result.baseType);
        ZrParser_InferredType_Free(state, &result);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_ffi_pointer_helpers_propagate_extern_wrapper_types(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - FFI Pointer Helpers Propagate Extern Wrapper Types";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "native extern(\"fixture\") {"
                "    struct NativePoint {"
                "        var x: i32;"
                "        pub var y: i32;"
                "    }"
                "}"
                "let ffi = import(\"zr.ffi\");"
                "var buffer = ffi.BufferHandle.allocate(8);"
                "var bytePtr = buffer.pin();"
                "var pointPtr = bytePtr.as({ kind: \"pointer\", to: NativePoint, direction: \"inout\" });"
                "var pointValue = pointPtr.read(NativePoint);"
                "pointPtr;"
                "pointValue;"
                "pointValue.y;";
        SZrString *sourceName = ZrCore_String_Create(state, "ffi_pointer_extern_wrapper_test.zr", 34);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);
        SZrAstNode *pointPtrExpr = ZR_NULL;
        SZrAstNode *pointValueExpr = ZR_NULL;
        SZrAstNode *pointFieldExpr = ZR_NULL;
        SZrInferredType result;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(9, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);
        for (TZrSize index = 0; index < 6; index++) {
            ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[index]);
            TEST_ASSERT_FALSE(cs->hasError);
        }

        pointPtrExpr = ast->data.script.statements->nodes[6]->data.expressionStatement.expr;
        pointValueExpr = ast->data.script.statements->nodes[7]->data.expressionStatement.expr;
        pointFieldExpr = ast->data.script.statements->nodes[8]->data.expressionStatement.expr;
        TEST_ASSERT_NOT_NULL(pointPtrExpr);
        TEST_ASSERT_NOT_NULL(pointValueExpr);
        TEST_ASSERT_NOT_NULL(pointFieldExpr);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, pointPtrExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("Ptr<NativePoint>", ZrCore_String_GetNativeString(result.typeName));
        ZrParser_InferredType_Free(state, &result);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, pointValueExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_OBJECT, result.baseType);
        TEST_ASSERT_NOT_NULL(result.typeName);
        TEST_ASSERT_EQUAL_STRING("NativePoint", ZrCore_String_GetNativeString(result.typeName));
        ZrParser_InferredType_Free(state, &result);

        ZrParser_InferredType_Init(state, &result, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(ZrParser_ExpressionType_Infer(cs, pointFieldExpr, &result));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_INT32, result.baseType);
        ZrParser_InferredType_Free(state, &result);

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_system_primitive_named_and_direct_types_compare_equally(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type System - Primitive Named And Direct Types Compare Equally";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        SZrInferredType namedString;
        SZrInferredType directString;
        SZrInferredType namedInt;
        SZrInferredType directInt;
        SZrInferredType int64Alias;
        SZrInferredType namedObject;
        SZrInferredType plainObject;
        SZrInferredType objectAlias;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);

        ZrParser_InferredType_InitFull(state,
                                       &namedString,
                                       ZR_VALUE_TYPE_STRING,
                                       ZR_FALSE,
                                       create_test_string(state, "string"));
        ZrParser_InferredType_Init(state, &directString, ZR_VALUE_TYPE_STRING);
        ZrParser_InferredType_InitFull(state,
                                       &namedInt,
                                       ZR_VALUE_TYPE_INT64,
                                       ZR_FALSE,
                                       create_test_string(state, "int"));
        ZrParser_InferredType_Init(state, &directInt, ZR_VALUE_TYPE_INT64);
        ZrParser_InferredType_InitFull(state,
                                       &int64Alias,
                                       ZR_VALUE_TYPE_INT64,
                                       ZR_FALSE,
                                       create_test_string(state, "i64"));
        ZrParser_InferredType_InitFull(state,
                                       &namedObject,
                                       ZR_VALUE_TYPE_OBJECT,
                                       ZR_FALSE,
                                       create_test_string(state, "Widget"));
        ZrParser_InferredType_Init(state, &plainObject, ZR_VALUE_TYPE_OBJECT);
        TEST_ASSERT_TRUE(inferred_type_from_type_name(
                cs, create_test_string(state, "object"), &objectAlias));

        TEST_ASSERT_TRUE(ZrParser_InferredType_Equal(&namedString, &directString));
        TEST_ASSERT_TRUE(ZrParser_InferredType_IsCompatible(&directString, &namedString));
        TEST_ASSERT_TRUE(ZrParser_InferredType_IsCompatible(&namedString, &directString));

        TEST_ASSERT_TRUE(ZrParser_InferredType_Equal(&namedInt, &directInt));
        TEST_ASSERT_TRUE(ZrParser_InferredType_Equal(&namedInt, &int64Alias));
        TEST_ASSERT_TRUE(ZrParser_InferredType_IsCompatible(&directInt, &namedInt));
        TEST_ASSERT_TRUE(ZrParser_InferredType_IsCompatible(&int64Alias, &directInt));

        TEST_ASSERT_FALSE(ZrParser_InferredType_Equal(&namedObject, &plainObject));
        TEST_ASSERT_FALSE(ZrParser_InferredType_IsCompatible(&plainObject, &namedObject));
        TEST_ASSERT_NULL(objectAlias.typeName);
        TEST_ASSERT_TRUE(ZrParser_InferredType_IsCompatible(&namedObject, &objectAlias));
        TEST_ASSERT_FALSE(ZrParser_InferredType_IsCompatible(&objectAlias, &namedObject));

        ZrParser_InferredType_Free(state, &objectAlias);
        ZrParser_InferredType_Free(state, &plainObject);
        ZrParser_InferredType_Free(state, &namedObject);
        ZrParser_InferredType_Free(state, &int64Alias);
        ZrParser_InferredType_Free(state, &directInt);
        ZrParser_InferredType_Free(state, &namedInt);
        ZrParser_InferredType_Free(state, &directString);
        ZrParser_InferredType_Free(state, &namedString);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

/* native 描述符类型名 "function" 是擦除后的可调用顶类型；带签名的闭包和函数值都应能隐式传入，
 * 反向收窄与非可调用值仍被拒绝。CT-1：此前 math.invokeCallback 拒收任何脚本函数。 */
static void test_type_system_native_function_tag_accepts_typed_callables(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type System - Native Function Tag Accepts Typed Callables";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        SZrInferredType erasedCallable;
        SZrInferredType typedClosure;
        SZrInferredType nativeFunction;
        SZrInferredType nullableTypedClosure;
        SZrInferredType plainString;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);

        TEST_ASSERT_TRUE(inferred_type_from_type_name(
                cs, create_test_string(state, "function"), &erasedCallable));
        TEST_ASSERT_EQUAL_INT(ZR_VALUE_TYPE_CLOSURE, erasedCallable.baseType);
        TEST_ASSERT_NULL(erasedCallable.typeName);
        ZrParser_InferredType_InitFull(state,
                                       &typedClosure,
                                       ZR_VALUE_TYPE_CLOSURE,
                                       ZR_FALSE,
                                       create_test_string(state, "fn(float) -> float"));
        ZrParser_InferredType_Init(state, &nativeFunction, ZR_VALUE_TYPE_FUNCTION);
        ZrParser_InferredType_InitFull(state,
                                       &nullableTypedClosure,
                                       ZR_VALUE_TYPE_CLOSURE,
                                       ZR_TRUE,
                                       create_test_string(state, "fn(float) -> float"));
        ZrParser_InferredType_Init(state, &plainString, ZR_VALUE_TYPE_STRING);

        TEST_ASSERT_TRUE(ZrParser_InferredType_IsCompatible(&typedClosure, &erasedCallable));
        TEST_ASSERT_TRUE(ZrParser_InferredType_IsCompatible(&nativeFunction, &erasedCallable));
        TEST_ASSERT_FALSE(ZrParser_InferredType_IsCompatible(&erasedCallable, &typedClosure));
        TEST_ASSERT_FALSE(ZrParser_InferredType_IsCompatible(&nullableTypedClosure, &erasedCallable));
        TEST_ASSERT_FALSE(ZrParser_InferredType_IsCompatible(&plainString, &erasedCallable));

        ZrParser_InferredType_Free(state, &plainString);
        ZrParser_InferredType_Free(state, &nullableTypedClosure);
        ZrParser_InferredType_Free(state, &nativeFunction);
        ZrParser_InferredType_Free(state, &typedClosure);
        ZrParser_InferredType_Free(state, &erasedCallable);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_environment_lookup_functions_deduplicates_exact_signature_from_parent_scope(void) {
    SZrTestTimer timer = {0};
    const char *testSummary =
            "Type Environment - Lookup Functions Deduplicates Exact Parent Scope Signature";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        SZrTypeEnvironment *childEnv = ZR_NULL;
        SZrInferredType returnType;
        SZrInferredType paramType;
        SZrArray paramTypes;
        SZrArray results;
        SZrString *functionName;

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);

        functionName = create_test_string(state, "NativeAdd");
        TEST_ASSERT_NOT_NULL(functionName);

        childEnv = ZrParser_TypeEnvironment_New(state);
        TEST_ASSERT_NOT_NULL(childEnv);
        childEnv->parent = cs->typeEnv;

        ZrParser_InferredType_Init(state, &returnType, ZR_VALUE_TYPE_INT32);
        ZrParser_InferredType_Init(state, &paramType, ZR_VALUE_TYPE_INT32);
        ZrCore_Array_Init(state, &paramTypes, sizeof(SZrInferredType), 2);
        ZrCore_Array_Push(state, &paramTypes, &paramType);
        ZrCore_Array_Push(state, &paramTypes, &paramType);

        TEST_ASSERT_TRUE(
                ZrParser_TypeEnvironment_RegisterFunction(state, cs->typeEnv, functionName, &returnType, &paramTypes));
        TEST_ASSERT_TRUE(
                ZrParser_TypeEnvironment_RegisterFunction(state, childEnv, functionName, &returnType, &paramTypes));

        ZrCore_Array_Construct(&results);
        TEST_ASSERT_TRUE(ZrParser_TypeEnvironment_LookupFunctions(state, childEnv, functionName, &results));
        TEST_ASSERT_EQUAL_UINT32(1, (TZrUInt32)results.length);

        ZrCore_Array_Free(state, &results);
        ZrCore_Array_Free(state, &paramTypes);
        ZrParser_InferredType_Free(state, &paramType);
        ZrParser_InferredType_Free(state, &returnType);
        ZrParser_TypeEnvironment_Free(state, childEnv);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_foreach_binds_iterated_element_type(void) {
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Foreach Binds Iterated Element Type";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        SZrCompilerState *cs = create_test_compiler_state(state);
        const char *source =
                "let container = import(\"zr.container\");"
                "let iteration = import(\"zr.iteration\");"
                "let {Array} = import(\"zr.container\");"
                "var dynamic: Array<int> = new container.Array<int>();"
                "var fixed = [1, 2, 3];"
                "var sum: int = 0;"
                "for (var item in fixed) { sum = sum + item; }"
                "for (var entry in dynamic) { sum = sum + entry; }";
        SZrString *sourceName = ZrCore_String_Create(state, "foreach_binding_type_test.zr", 28);
        SZrAstNode *ast = ZrParser_Parse(state, source, strlen(source), sourceName);

        TEST_ASSERT_NOT_NULL(state);
        TEST_ASSERT_NOT_NULL(cs);
        TEST_ASSERT_NOT_NULL(ast);
        TEST_ASSERT_EQUAL_INT(ZR_AST_SCRIPT, ast->type);
        TEST_ASSERT_NOT_NULL(ast->data.script.statements);
        TEST_ASSERT_EQUAL_INT(8, (int)ast->data.script.statements->count);

        cs->currentFunction = ZrCore_Function_New(state);
        TEST_ASSERT_NOT_NULL(cs->currentFunction);

        for (TZrSize index = 0; index < ast->data.script.statements->count; index++) {
            ZrParser_Statement_Compile(cs, ast->data.script.statements->nodes[index]);
            TEST_ASSERT_FALSE(cs->hasError);
        }

        ZrCore_Function_Free(state, cs->currentFunction);
        cs->currentFunction = ZR_NULL;
        ZrParser_Ast_Free(state, ast);
        destroy_test_compiler_state(cs);
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_cyclic_import_entry_value_read_rejects_same_scc(void) {
    static const SZrImportTestFixtureSource kFixtures[] = {
            {
                    "a",
                    (const TZrByte *)
                            "var b = import(\"b\");\n"
                            "pub var a1 = b.b1;\n",
                    sizeof("var b = import(\"b\");\n"
                           "pub var a1 = b.b1;\n") - 1,
                    ZR_FALSE,
            },
            {
                    "b",
                    (const TZrByte *)
                            "var a = import(\"a\");\n"
                            "pub var b1 = a.a1;\n",
                    sizeof("var a = import(\"a\");\n"
                           "pub var b1 = a.a1;\n") - 1,
                    ZR_FALSE,
            },
    };
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Cyclic Import Entry Value Read Rejects Same SCC";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        const char *source = "let a = import(\"a\");\nreturn 0;\n";
        SZrString *sourceName = ZrCore_String_Create(state, "cyclic_import_entry_value_read_reject.zr", 40);
        SZrFunction *entryFunction = ZR_NULL;

        TEST_ASSERT_NOT_NULL(state);
        install_import_test_fixtures(state, kFixtures, ZR_ARRAY_COUNT(kFixtures));

        entryFunction = ZrParser_Source_Compile(state, source, strlen(source), sourceName);
        TEST_ASSERT_NULL(entryFunction);

        state->global->sourceLoader = ZR_NULL;
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_cyclic_import_unsafe_imported_call_rejects_same_scc(void) {
    static const SZrImportTestFixtureSource kFixtures[] = {
            {
                    "a",
                    (const TZrByte *)
                            "var b = import(\"b\");\n"
                            "pub var a1 = 7;\n"
                            "pub var value = b.readA();\n",
                    sizeof("var b = import(\"b\");\n"
                           "pub var a1 = 7;\n"
                           "pub var value = b.readA();\n") - 1,
                    ZR_FALSE,
            },
            {
                    "b",
                    (const TZrByte *)
                            "var a = import(\"a\");\n"
                            "pub fn readA(): int {\n"
                            "    return a.a1;\n"
                            "}\n",
                    sizeof("var a = import(\"a\");\n"
                           "pub fn readA(): int {\n"
                           "    return a.a1;\n"
                           "}\n") - 1,
                    ZR_FALSE,
            },
    };
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Cyclic Import Unsafe Imported Call Rejects Same SCC";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        const char *source = "let a = import(\"a\");\nreturn 0;\n";
        SZrString *sourceName = ZrCore_String_Create(state, "cyclic_import_unsafe_call_reject.zr", 34);
        SZrFunction *entryFunction = ZR_NULL;

        TEST_ASSERT_NOT_NULL(state);
        install_import_test_fixtures(state, kFixtures, ZR_ARRAY_COUNT(kFixtures));

        entryFunction = ZrParser_Source_Compile(state, source, strlen(source), sourceName);
        TEST_ASSERT_NULL(entryFunction);

        state->global->sourceLoader = ZR_NULL;
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

static void test_type_inference_cyclic_import_local_import_outside_entry_path_passes(void) {
    static const SZrImportTestFixtureSource kFixtures[] = {
            {
                    "a",
                    (const TZrByte *)
                            "pub fn later(): int {\n"
                            "    var b = import(\"b\");\n"
                            "    return b.value;\n"
                            "}\n"
                            "pub fn seed(): int {\n"
                            "    return 5;\n"
                            "}\n",
                    sizeof("pub fn later(): int {\n"
                           "    var b = import(\"b\");\n"
                           "    return b.value;\n"
                           "}\n"
                           "pub fn seed(): int {\n"
                           "    return 5;\n"
                           "}\n") - 1,
                    ZR_FALSE,
            },
            {
                    "b",
                    (const TZrByte *)
                            "var a = import(\"a\");\n"
                            "pub var value = 9;\n",
                    sizeof("var a = import(\"a\");\n"
                           "pub var value = 9;\n") - 1,
                    ZR_FALSE,
            },
    };
    SZrTestTimer timer = {0};
    const char *testSummary = "Type Inference - Cyclic Import Local Import Outside Entry Path Passes";

    TEST_START(testSummary);
    timer.startTime = clock();

    {
        SZrState *state = create_test_state();
        const char *source = "let a = import(\"a\");\nreturn a.seed();\n";
        SZrString *sourceName = ZrCore_String_Create(state, "cyclic_import_local_deferred_pass.zr", 35);
        SZrFunction *entryFunction = ZR_NULL;

        TEST_ASSERT_NOT_NULL(state);
        install_import_test_fixtures(state, kFixtures, ZR_ARRAY_COUNT(kFixtures));

        entryFunction = ZrParser_Source_Compile(state, source, strlen(source), sourceName);
        TEST_ASSERT_NOT_NULL(entryFunction);
        ZrCore_Function_Free(state, entryFunction);

        state->global->sourceLoader = ZR_NULL;
        destroy_test_state(state);
    }

    timer.endTime = clock();
    TEST_PASS_CUSTOM(timer, testSummary);
    TEST_DIVIDER();
}

// 主测试函数
#include "test_type_inference_dynamic_return.inc"
#include "test_type_inference_extern_visibility_cases.h"
#include "test_type_inference_nested_calls.inc"

int main(void) {
    printf("\n");
    TEST_MODULE_DIVIDER();
    printf("ZR-VM Type Inference System Unit Tests\n");
    TEST_MODULE_DIVIDER();
    printf("\n");

    UNITY_BEGIN();

    // 字面量类型推断测试
    printf("==========\n");
    printf("Literal Type Inference Tests\n");
    printf("==========\n");
    RUN_TEST(test_type_inference_integer_literal);
    RUN_TEST(test_type_inference_small_integer_literal_defaults_to_int64);
    RUN_TEST(test_type_inference_records_literal_expression_and_numeric_facts);
    RUN_TEST(test_compiler_state_initializes_semantic_context);
    RUN_TEST(test_type_environment_registers_semantic_records);
    RUN_TEST(test_type_environment_registers_function_overloads);
    RUN_TEST(test_type_inference_resolves_best_function_overload);
    RUN_TEST(test_convert_ast_type_registers_generic_instance_semantics);
    RUN_TEST(test_convert_ast_type_preserves_ownership_qualifier);
    RUN_TEST(test_intrinsic_ownership_generic_types_convert_to_owner_qualifiers);
    RUN_TEST(test_convert_ast_type_preserves_qualified_root_module_member_name);
    RUN_TEST(test_intrinsic_share_preserves_ownership_qualifier);
    RUN_TEST(test_ownership_intrinsic_type_inference_rejects_invalid_operands);
    RUN_TEST(test_unique_instance_only_calls_borrowed_methods);
    RUN_TEST(test_unique_value_is_compatible_with_borrowed_parameter);
    RUN_TEST(test_weak_value_requires_wake_before_borrowed_parameter);
    RUN_TEST(test_weak_receiver_direct_access_infers_guarded_target_type);
    RUN_TEST(test_borrowed_value_cannot_flow_to_plain_parameter);
    RUN_TEST(test_loaned_value_cannot_flow_to_plain_parameter);
    RUN_TEST(test_owned_value_rejects_implicit_plain_parameter_flow);
    RUN_TEST(test_ownership_escape_diagnostics_apply_to_assignment_expressions);
    RUN_TEST(test_ownership_escape_diagnostics_apply_to_field_assignment_expressions);
    RUN_TEST(test_borrowed_and_loaned_values_cannot_escape_through_assignment);
    RUN_TEST(test_borrowed_and_loaned_values_bind_to_compatible_references);
    RUN_TEST(test_owned_value_rejects_implicit_plain_flow);
    RUN_TEST(test_nested_ownership_generic_arguments_cannot_escape_through_assignment);
    RUN_TEST(test_move_only_struct_assignment_rejects_implicit_copy);
    RUN_TEST(test_move_only_struct_argument_rejects_by_value_call);
    RUN_TEST(test_parser_supports_ownership_types_and_template_strings);
    RUN_TEST(test_using_statement_compilation_records_cleanup_plan);
    RUN_TEST(test_using_statement_cleanup_plan_records_ownership_generic_kind);
    RUN_TEST(test_template_string_compilation_records_semantic_segments);
    RUN_TEST(test_type_inference_float_literal);
    RUN_TEST(test_type_inference_string_literal);
    RUN_TEST(test_type_inference_template_string_literal_is_string);
    RUN_TEST(test_type_inference_import_native_module_keeps_module_name);
    RUN_TEST(test_type_inference_type_query_returns_reflection_type);
    RUN_TEST(test_convert_function_ast_type_to_callable_inferred_type);
    RUN_TEST(test_type_inference_function_type_annotation_accepts_lambda_assignment);
    RUN_TEST(test_type_inference_type_query_callable_value_returns_reflection_type);
    RUN_TEST(test_type_inference_iteration_names_require_explicit_import);
    RUN_TEST(test_type_inference_iteration_names_accept_module_qualified_and_destructured_imports);
    RUN_TEST(test_type_inference_builtin_value_helpers_require_explicit_import);
    RUN_TEST(test_type_inference_legacy_builtin_aliases_fail_with_canonical_diagnostics);
    RUN_TEST(test_type_inference_type_value_aliases_can_be_used_in_type_position);
    RUN_TEST(test_type_inference_native_prototype_construction_returns_native_type);
    RUN_TEST(test_type_inference_native_constructor_resolves_module_variable_binding);
    RUN_TEST(test_type_inference_native_generic_iterable_propagates_protocol);
    RUN_TEST(test_type_inference_rejects_ordinary_prototype_call);
    RUN_TEST(test_type_inference_native_boxed_new_returns_registered_type);
    RUN_TEST(test_type_inference_native_generic_boxed_new_returns_closed_registered_type);
    RUN_TEST(test_type_inference_native_generic_constraint_mismatch_is_rejected);
    RUN_TEST(test_type_inference_source_generic_class_boxed_new_returns_closed_registered_type);
    RUN_TEST(test_type_inference_source_class_boxed_new_succeeds_without_prior_declaration_compile);
    RUN_TEST(test_type_inference_source_generic_class_member_substitutes_closed_field_type);
    RUN_TEST(test_type_inference_source_generic_struct_value_init_returns_closed_registered_type);
    RUN_TEST(test_type_inference_source_const_generic_boxed_new_returns_closed_registered_type);
    RUN_TEST(test_type_inference_source_const_generic_boxed_new_succeeds_without_prior_declaration_compile);
    RUN_TEST(test_type_inference_source_generic_function_supports_explicit_arguments_and_inference);
    RUN_TEST(test_type_inference_source_generic_function_reports_explicit_arity_mismatch);
    RUN_TEST(test_type_inference_source_generic_function_reports_cannot_infer_type_argument);
    RUN_TEST(test_type_inference_source_generic_function_reports_type_argument_kind_mismatch);
    RUN_TEST(test_type_inference_source_generic_function_reports_conflicting_inference);
    RUN_TEST(test_type_inference_source_generic_method_supports_explicit_arguments_inference_and_receiver_closure);
    RUN_TEST(test_type_inference_source_const_generic_method_supports_explicit_arguments_and_inference);
    RUN_TEST(test_type_inference_source_const_generic_method_reports_const_argument_kind_mismatch);
    RUN_TEST(test_type_inference_parameter_passing_mode_in_rejects_reassignment);
    RUN_TEST(test_type_inference_parameter_passing_modes_out_and_ref_require_assignable_arguments);
    RUN_TEST(test_type_inference_out_parameter_requires_definite_assignment_on_all_paths);
    RUN_TEST(test_type_inference_source_generic_interface_registration_preserves_variance_and_rejects_construction);
    RUN_TEST(test_type_inference_source_interface_members_flow_through_inheritance_chain);
    RUN_TEST(test_type_inference_source_generic_constraint_accepts_source_interface_implementation);
    RUN_TEST(test_type_inference_source_generic_constraint_mismatch_rejects_non_implementing_type);
    RUN_TEST(test_type_inference_source_generic_inheritance_substitutes_closed_base_member_type);
    RUN_TEST(test_type_inference_source_class_and_struct_constraints_are_enforced);
    RUN_TEST(test_type_inference_source_owner_constraint_is_enforced);
    RUN_TEST(test_type_inference_source_specific_owner_constraints_are_enforced);
    RUN_TEST(test_type_inference_container_dotted_generic_new_returns_closed_registered_type);
    RUN_TEST(test_type_inference_container_computed_access_uses_registered_meta_types);
    RUN_TEST(test_type_inference_ffi_pointer_helpers_propagate_registered_pointer_types);
    RUN_TEST(test_type_inference_ffi_pointer_helpers_propagate_extern_wrapper_types);
    RUN_TEST(test_type_system_primitive_named_and_direct_types_compare_equally);
    RUN_TEST(test_type_system_native_function_tag_accepts_typed_callables);
    RUN_TEST(test_type_environment_lookup_functions_deduplicates_exact_signature_from_parent_scope);
    RUN_TEST(test_type_inference_foreach_binds_iterated_element_type);
    RUN_TEST(test_type_inference_native_enum_construction_returns_enum_type);
    RUN_TEST(test_type_inference_native_enum_member_access_returns_enum_type);
    RUN_TEST(test_type_inference_native_interface_construction_is_rejected);
    RUN_TEST(test_type_inference_native_interface_members_flow_through_implements_chain);
    RUN_TEST(test_type_inference_source_extern_function_call_uses_declared_return_type);
    RUN_TEST(test_type_inference_source_extern_enum_member_access_returns_enum_type);
    RUN_TEST(test_type_inference_source_extern_struct_construction_returns_struct_type);
    RUN_TEST(test_type_inference_source_import_function_call_uses_exported_signature);
    RUN_TEST(test_type_inference_source_import_function_member_preserves_metadata_signature_identity);
    RUN_TEST(test_type_inference_source_import_keeps_same_name_signature_candidates);
    RUN_TEST(test_type_inference_source_import_function_call_rejects_argument_mismatch);
    RUN_TEST(test_nested_native_call_uses_parameter_type);
    RUN_TEST(test_nested_native_call_uses_inferred_local_type);
    RUN_TEST(test_nested_source_call_uses_local_type);
    RUN_TEST(test_nested_source_call_uses_parameter_type);
    RUN_TEST(test_nested_call_effect_selects_float_overload);
    RUN_TEST(test_direct_native_call_rejects_string_for_int);
    RUN_TEST(test_nested_native_call_rejects_string_for_int);
    RUN_TEST(test_type_inference_source_import_member_chain_uses_returned_prototype_type);
    RUN_TEST(test_type_inference_cyclic_import_entry_value_read_rejects_same_scc);
    RUN_TEST(test_type_inference_cyclic_import_unsafe_imported_call_rejects_same_scc);
    RUN_TEST(test_type_inference_cyclic_import_local_import_outside_entry_path_passes);
    RUN_TEST(test_type_inference_destructured_native_type_import_allows_unqualified_generic_usage);
    RUN_TEST(test_type_inference_destructured_native_type_import_registers_closed_variable_type);
    RUN_TEST(test_type_inference_qualified_native_type_annotation_accepts_matching_destructured_generic_instance);
    RUN_TEST(test_type_inference_native_import_requires_explicit_binding_for_unqualified_generic_type_annotation);
    RUN_TEST(test_type_inference_native_import_requires_explicit_binding_for_unqualified_generic_construct_target);
    RUN_TEST(test_type_inference_destructured_native_type_import_rejects_second_pair_declaration);
    RUN_TEST(test_type_inference_source_import_array_assignment_rejects_incompatible_value);
    RUN_TEST(test_type_inference_source_import_array_preserves_iterable_protocol);
    RUN_TEST(test_type_inference_binary_import_function_call_uses_exported_signature);
    RUN_TEST(test_type_inference_binary_import_function_member_preserves_metadata_signature_identity);
    RUN_TEST(test_type_inference_binary_import_keeps_same_name_signature_candidates);
    RUN_TEST(test_type_inference_binary_import_function_call_rejects_argument_mismatch);
    RUN_TEST(test_type_inference_native_import_function_member_preserves_metadata_signature_identity);
    RUN_TEST(test_type_inference_native_generic_receiver_call_publishes_closed_contract);
    RUN_TEST(test_type_inference_binary_import_generic_function_publishes_closed_contract);
    RUN_TEST(test_type_inference_native_method_call_rejects_registered_parameter_mismatch);
    RUN_TEST(test_type_inference_native_instance_method_uses_registered_return_type);
    RUN_TEST(test_type_inference_native_nested_module_method_call_returns_null);
    RUN_TEST(test_type_inference_native_fs_info_field_uses_registered_field_type);
    RUN_TEST(test_type_inference_native_process_arguments_is_array);
    RUN_TEST(test_type_inference_native_struct_field_access_uses_registered_field_type);
    RUN_TEST(test_type_inference_native_vm_loaded_modules_element_field_uses_registered_type);
    RUN_TEST(test_type_inference_boolean_literal);

    // 表达式类型推断测试
    printf("==========\n");
    printf("Expression Type Inference Tests\n");
    printf("==========\n");
    RUN_TEST(test_type_inference_records_binary_expression_and_numeric_facts);
    RUN_TEST(test_type_inference_binary_expression);
    RUN_TEST(test_dynamic_object_local_return_expression_keeps_unknown_type_identity);

    printf("\n");
    TEST_MODULE_DIVIDER();
    RUN_TEST(test_ffi_extern_wrapper_default_private_field_is_rejected);
    RUN_TEST(test_ffi_extern_wrapper_explicit_private_field_is_rejected);
    RUN_TEST(test_ffi_extern_wrapper_public_field_keeps_provider_types);

    printf("All Test Cases Completed\n");
    TEST_MODULE_DIVIDER();
    printf("\n");

    return UNITY_END();
}
