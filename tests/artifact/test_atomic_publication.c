#include "zr_vm_common/zr_atomic_file.h"

/* CTest supplies a private working directory. Two open writers model the
 * overlap without relying on scheduler timing or platform-specific threads. */
static int contains(const char *path, const char *expected) {
    char data[32];
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t n = fread(data, 1, sizeof(data), f);
    int ok = !ferror(f) && n == strlen(expected) && memcmp(data, expected, n) == 0;
    return fclose(f) == 0 && ok;
}

#define REQUIRE(expr) do { if (!(expr)) { fprintf(stderr, "failed: %s\n", #expr); return 1; } } while (0)

int main(void) {
    const char *path = "artifact.bin";
    ZrAtomicFile seed, pending, winner;
    REQUIRE(ZrAtomicFile_Open(&seed, path));
    REQUIRE(fputs("old", seed.stream) >= 0 && ZrAtomicFile_Finish(&seed, 1));
    REQUIRE(ZrAtomicFile_Open(&pending, path));
    REQUIRE(fputs("partial", pending.stream) >= 0 && fflush(pending.stream) == 0);
    REQUIRE(contains(path, "old"));
    REQUIRE(ZrAtomicFile_Open(&winner, path));
    REQUIRE(fputs("replacement", winner.stream) >= 0 && ZrAtomicFile_Finish(&winner, 1));
    REQUIRE(contains(path, "replacement"));
    REQUIRE(!ZrAtomicFile_Finish(&pending, 0));
    REQUIRE(contains(path, "replacement"));
    REQUIRE(remove(path) == 0);
    return 0;
}
