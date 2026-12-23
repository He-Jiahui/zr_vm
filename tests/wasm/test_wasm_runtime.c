#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"
#include "harness/path_support.h"
#include "zr_vm_common/zr_io_conf.h"
#include "zr_vm_wasm_runtime/wasm_runtime.h"

#define HEADER_SIZE_WIDTH_OFFSET 25u
#define HEADER_VALUE_ABI_OFFSET 29u

static TZrChar *source;
static TZrBytePtr artifact;
static TZrSize artifactLength;
static char *json;

void setUp(void) {
    source = ZR_NULL;
    artifact = ZR_NULL;
    artifactLength = 0u;
    json = NULL;
}

void tearDown(void) {
    ZrWasmRuntime_FreeText(json);
    free(artifact);
    free(source);
}

static void compile_fixture(const char *name) {
    TZrChar path[ZR_TESTS_PATH_MAX];
    TZrSize sourceLength = 0u;
    snprintf(path, sizeof(path), "%s/wasm/fixtures/%s.zr", ZR_VM_TESTS_SOURCE_DIR, name);
    source = ZrTests_ReadTextFile(path, &sourceLength);
    TEST_ASSERT_NOT_NULL_MESSAGE(source, path);
    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact("wasm_runtime", "", name, ".zro", path, sizeof(path)));
    TEST_ASSERT_TRUE(ZrTests_Path_EnsureParentDirectory(path));
    TEST_ASSERT_EQUAL_INT(1, ZrWasmRuntime_Compile(source, name, path));
    TEST_ASSERT_TRUE(ZrTests_ReadFileBytes(path, &artifact, &artifactLength));
}

static void run_artifact(const char *name) {
    ZrWasmRuntime_FreeText(json);
    json = ZrWasmRuntime_RunArtifact(artifact, artifactLength, name);
    TEST_ASSERT_NOT_NULL(json);
}

static void expect_json(const char *expected) {
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(json, expected), json);
}

static void test_result_round_trips_through_an_artifact(void) {
    compile_fixture("result");
    run_artifact("result");
    expect_json("\"status\":\"ok\",\"type\":\"string\"");
    expect_json("\"value\":\"fib=610 total=16 spare=2 wide=12884901888\"");
}

static void test_float_keeps_full_precision(void) {
    compile_fixture("number");
    run_artifact("number");
    expect_json("\"type\":\"float\",\"value\":\"0.30000000000000004\"");
}

static void test_unhandled_throw_reports_its_error(void) {
    compile_fixture("thrown");
    run_artifact("thrown");
    expect_json("\"status\":\"throw\"");
    expect_json("boom");
}

static void test_gc_loop_collects_and_keeps_live_objects(void) {
    compile_fixture("gc_loop");
    run_artifact("gc_loop");
    expect_json("\"status\":\"ok\",\"type\":\"int\",\"value\":\"45000149000\"");
    TEST_ASSERT_NULL_MESSAGE(strstr(json, "\"collections\":0,"), json);
}

static void test_header_uses_fixed_sizes_and_names_the_pointer_width(void) {
    compile_fixture("number");
    TEST_ASSERT_EQUAL_UINT8(8u, artifact[HEADER_SIZE_WIDTH_OFFSET]);
    TEST_ASSERT_EQUAL_UINT8(ZR_IO_VALUE_ABI, artifact[HEADER_VALUE_ABI_OFFSET]);
#if UINTPTR_MAX == UINT64_MAX
    /* Existing 64-bit artifacts must stay byte-identical. */
    TEST_ASSERT_EQUAL_UINT8(0u, artifact[HEADER_VALUE_ABI_OFFSET]);
#endif
}

static void test_artifact_for_another_pointer_width_is_rejected(void) {
    compile_fixture("number");
    artifact[HEADER_VALUE_ABI_OFFSET] =
            ZR_IO_VALUE_ABI == ZR_IO_VALUE_ABI_POINTER_64 ? ZR_IO_VALUE_ABI_POINTER_32 : ZR_IO_VALUE_ABI_POINTER_64;
    run_artifact("number");
    expect_json("\"status\":\"load_error\"");
    artifact[HEADER_VALUE_ABI_OFFSET] = ZR_IO_VALUE_ABI;
    run_artifact("number");
    expect_json("\"status\":\"ok\"");
}

static void test_truncated_artifact_is_rejected(void) {
    compile_fixture("number");
    artifactLength /= 2u;
    run_artifact("number");
    expect_json("\"status\":\"load_error\"");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_result_round_trips_through_an_artifact);
    RUN_TEST(test_float_keeps_full_precision);
    RUN_TEST(test_unhandled_throw_reports_its_error);
    RUN_TEST(test_gc_loop_collects_and_keeps_live_objects);
    RUN_TEST(test_header_uses_fixed_sizes_and_names_the_pointer_width);
    RUN_TEST(test_artifact_for_another_pointer_width_is_rejected);
    RUN_TEST(test_truncated_artifact_is_rejected);
    return UNITY_END();
}
