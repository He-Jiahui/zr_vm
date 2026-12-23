#include <stdio.h>
#include <stdlib.h>

#include "harness/path_support.h"
#include "zr_vm_wasm_runtime/wasm_runtime.h"

/* Native side of wasm_runtime_parity_test.js: compile one fixture, run its .zro
 * and print the same JSON the browser module returns. The artifact is kept so
 * the script can also feed a 64-bit .zro to the wasm32 runtime. */
int main(int argc, char **argv) {
    TZrChar *source = ZR_NULL;
    TZrBytePtr bytes = ZR_NULL;
    TZrSize length = 0u;
    char *json = NULL;
    int result = 1;

    if (argc != 4) {
        fprintf(stderr, "usage: %s <fixture.zr> <module name> <artifact.zro>\n", argv[0]);
        return 2;
    }
    source = ZrTests_ReadTextFile(argv[1], &length);
    if (source != ZR_NULL && ZrWasmRuntime_Compile(source, argv[2], argv[3]) &&
        ZrTests_ReadFileBytes(argv[3], &bytes, &length)) {
        json = ZrWasmRuntime_RunArtifact(bytes, length, argv[2]);
    }
    if (json != NULL) {
        printf("%s\n", json);
        result = 0;
    }
    ZrWasmRuntime_FreeText(json);
    free(bytes);
    free(source);
    return result;
}
