#ifndef ZR_VM_TESTS_AOT_C_TYPED_FAST_PATH_CHECK_H
#define ZR_VM_TESTS_AOT_C_TYPED_FAST_PATH_CHECK_H

#include <string.h>
#include "unity.h"

/* Only the handler's boxed native call may sync the result. Locate the full-AOT
 * thunk block itself; a sync in another branch says nothing about this path. */
static inline void assert_no_sync_in_typed_fast_path(const char *text, const char *marker, const char *syncCall) {
    TEST_ASSERT_NOT_NULL(marker);
    const char *fast = strstr(text, marker);
    TEST_ASSERT_NOT_NULL(fast);
    const char *end = strchr(fast, '}');
    TEST_ASSERT_NOT_NULL(end);
    const char *sync = strstr(fast, syncCall);
    TEST_ASSERT_TRUE(sync == NULL || end < sync);
}
#endif
