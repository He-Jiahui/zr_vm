#include "unity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#endif

#include "compiler/compiler.h"
#include "harness/runtime_support.h"
#include "zr_vm_core/string.h"
#include "zr_vm_parser/ast.h"
#include "zr_vm_parser/parser.h"

/* 导入收集在小栈工作线程上运行：原递归实现每层 AST 约占 4 KiB 原生栈，
 * 这里的深度在 256 KiB 栈上必然溢出；显式工作栈实现与深度无关。 */
#define ZR_IMPORT_DEPTH_TEST_STACK_BYTES (256u * 1024u)
#define ZR_IMPORT_DEPTH_TEST_LOGICAL_TERMS 2000u
#define ZR_IMPORT_DEPTH_TEST_LADDER_ARMS 60u

typedef struct SZrImportDepthJob {
    SZrAstNode *ast;
    SZrCliStringList *imports;
    TZrBool result;
} SZrImportDepthJob;

static SZrState *g_state;

void setUp(void) {
    g_state = ZrTests_Runtime_State_Create(ZR_NULL);
    TEST_ASSERT_NOT_NULL(g_state);
}

void tearDown(void) {
    if (g_state != ZR_NULL) {
        ZrTests_Runtime_State_Destroy(g_state);
        g_state = ZR_NULL;
    }
}

static void import_depth_job_run(SZrImportDepthJob *job) {
    job->result = ZrCli_Compiler_CollectImportsFromAst(job->ast, job->imports);
}

#if defined(_WIN32)
static DWORD WINAPI import_depth_job_entry(LPVOID argument) {
    import_depth_job_run((SZrImportDepthJob *) argument);
    return 0;
}

static TZrBool import_depth_run_on_small_stack(SZrImportDepthJob *job) {
    HANDLE thread = CreateThread(ZR_NULL,
                                 ZR_IMPORT_DEPTH_TEST_STACK_BYTES,
                                 import_depth_job_entry,
                                 job,
                                 STACK_SIZE_PARAM_IS_A_RESERVATION,
                                 ZR_NULL);
    if (thread == ZR_NULL) {
        return ZR_FALSE;
    }
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    return ZR_TRUE;
}
#else
static void *import_depth_job_entry(void *argument) {
    import_depth_job_run((SZrImportDepthJob *) argument);
    return ZR_NULL;
}

static TZrBool import_depth_run_on_small_stack(SZrImportDepthJob *job) {
    pthread_attr_t attributes;
    pthread_t thread;
    int created;

    if (pthread_attr_init(&attributes) != 0) {
        return ZR_FALSE;
    }
    if (pthread_attr_setstacksize(&attributes, ZR_IMPORT_DEPTH_TEST_STACK_BYTES) != 0) {
        pthread_attr_destroy(&attributes);
        return ZR_FALSE;
    }
    created = pthread_create(&thread, &attributes, import_depth_job_entry, job);
    pthread_attr_destroy(&attributes);
    if (created != 0) {
        return ZR_FALSE;
    }
    return (TZrBool) (pthread_join(thread, ZR_NULL) == 0);
}
#endif

static TZrChar *import_depth_append(TZrChar *cursor, const TZrChar *text) {
    TZrSize length = strlen(text);
    memcpy(cursor, text, length);
    return cursor + length;
}

/* 左结合的长 || 链（首项位于最深处）加上一条 else-if 阶梯；import 分布在两端以检查顺序和去重。 */
static TZrChar *import_depth_build_source(TZrSize *outLength) {
    TZrSize capacity = 4096u + ZR_IMPORT_DEPTH_TEST_LOGICAL_TERMS * 16u + ZR_IMPORT_DEPTH_TEST_LADDER_ARMS * 96u;
    TZrChar *source = (TZrChar *) malloc(capacity);
    TZrChar *cursor = source;
    TZrChar arm[96];

    if (source == ZR_NULL) {
        return ZR_NULL;
    }
    cursor = import_depth_append(cursor, "var head = import(\"alpha\");\n");
    cursor = import_depth_append(cursor, "var chain = import(\"beta\") == null");
    for (TZrSize index = 0; index < ZR_IMPORT_DEPTH_TEST_LOGICAL_TERMS; index++) {
        cursor = import_depth_append(cursor, " || false");
    }
    cursor = import_depth_append(cursor, " || import(\"gamma\") == null || import(\"alpha\") == null;\n");
    cursor = import_depth_append(cursor, "var pick = 0;\n");
    for (TZrSize index = 0; index < ZR_IMPORT_DEPTH_TEST_LADDER_ARMS; index++) {
        const TZrChar *body = index == 0u ? "var first = import(\"ladder_first\");"
                              : index + 1u == ZR_IMPORT_DEPTH_TEST_LADDER_ARMS ? "var last = import(\"ladder_last\");"
                                                                                : "pick = 1;";
        snprintf(arm, sizeof(arm), "%sif (pick == %u) { %s }", index == 0u ? "" : " else ", (unsigned) index, body);
        cursor = import_depth_append(cursor, arm);
    }
    cursor = import_depth_append(cursor, " else { var tail = import(\"ladder_else\"); }\n");
    *cursor = '\0';
    *outLength = (TZrSize) (cursor - source);
    return source;
}

static void test_collect_imports_from_deep_ast_on_small_stack(void) {
    static const TZrChar *expected[] = {"alpha", "beta", "gamma", "ladder_first", "ladder_last", "ladder_else"};
    SZrCliStringList imports;
    SZrImportDepthJob job;
    SZrString *sourceName;
    SZrAstNode *ast;
    TZrChar *source;
    TZrSize sourceLength = 0;
    TZrBool threadRan;

    source = import_depth_build_source(&sourceLength);
    TEST_ASSERT_NOT_NULL(source);
    sourceName = ZrCore_String_Create(g_state, "import_depth.zr", 15);
    ast = ZrParser_Parse(g_state, source, sourceLength, sourceName);
    free(source);
    TEST_ASSERT_NOT_NULL(ast);

    ZrCli_Project_StringList_Init(&imports);
    job.ast = ast;
    job.imports = &imports;
    job.result = ZR_FALSE;
    threadRan = import_depth_run_on_small_stack(&job);

    TEST_ASSERT_TRUE(threadRan);
    TEST_ASSERT_TRUE(job.result);
    TEST_ASSERT_EQUAL_UINT64(sizeof(expected) / sizeof(expected[0]), imports.count);
    for (TZrSize index = 0; index < imports.count; index++) {
        TEST_ASSERT_EQUAL_STRING(expected[index], imports.items[index]);
    }

    ZrCli_Project_StringList_Free(&imports);
    ZrParser_Ast_Free(g_state, ast);
}

static void test_collect_imports_ignores_null_root(void) {
    SZrCliStringList imports;

    ZrCli_Project_StringList_Init(&imports);
    TEST_ASSERT_TRUE(ZrCli_Compiler_CollectImportsFromAst(ZR_NULL, &imports));
    TEST_ASSERT_EQUAL_UINT64(0u, imports.count);
    ZrCli_Project_StringList_Free(&imports);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_collect_imports_from_deep_ast_on_small_stack);
    RUN_TEST(test_collect_imports_ignores_null_root);
    return UNITY_END();
}
