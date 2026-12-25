//
// Loopback publication of a native interface description.
//

#ifndef _WIN32
#define _POSIX_C_SOURCE 200112L
#endif

#include "unity.h"

#include "zr_vm_lib_network/interface_publisher.h"
#include "zr_vm_library/file.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#endif

#define FIRST "{\"schema_version\":1,\"modules\":[]}"
#define SECOND "{\"schema_version\":1,\"modules\":[],\"revision\":2}"
#define DIRECTORY ZR_TEST_PUBLISHER_ROOT "/" ZR_NETWORK_INTERFACE_DIRECTORY
#define ENDPOINT_FILE DIRECTORY "/" ZR_NETWORK_INTERFACE_ENDPOINT_FILE
#define CATALOG_FILE DIRECTORY "/" ZR_NETWORK_INTERFACE_CATALOG_FILE

static void test_sleep_ms(unsigned milliseconds) {
#ifdef _WIN32
    Sleep(milliseconds);
#else
    struct timespec delay = {0, (long)milliseconds * 1000000L};

    (void)nanosleep(&delay, NULL);
#endif
}

static void remove_root(void) {
    if (ZrLibrary_File_Exist(ZR_TEST_PUBLISHER_ROOT) != ZR_LIBRARY_FILE_NOT_EXIST) {
        TEST_ASSERT_TRUE(ZrLibrary_File_Delete(ZR_TEST_PUBLISHER_ROOT, ZR_TRUE));
    }
}

void setUp(void) { remove_root(); }
void tearDown(void) { remove_root(); }

static char *read_file(const char *path) {
    FILE *file = fopen(path, "rb");
    char *text;
    size_t length;

    if (file == NULL) {
        return NULL;
    }
    text = (char *)calloc(1U, 1024U * 1024U);
    TEST_ASSERT_NOT_NULL(text);
    length = fread(text, 1U, 1024U * 1024U - 1U, file);
    text[length] = '\0';
    fclose(file);
    return text;
}

static void expect_file(const char *path, const char *expected) {
    char *actual = read_file(path);

    TEST_ASSERT_NOT_NULL_MESSAGE(actual, path);
    TEST_ASSERT_EQUAL_STRING(expected, actual);
    free(actual);
}

static void wait_for_file(const char *path, const char *expected) {
    for (int attempt = 0; attempt < 500; attempt++) {
        char *actual = read_file(path);
        int equal = actual != NULL && strcmp(actual, expected) == 0;

        free(actual);
        if (equal) {
            return;
        }
        test_sleep_ms(10U);
    }
    TEST_FAIL_MESSAGE(path);
}

static ZrNetworkInterfacePublisher *start(const char *text) {
    ZrNetworkInterfacePublisher *publisher = ZR_NULL;
    TZrChar error[256] = {0};

    TEST_ASSERT_TRUE_MESSAGE(
            ZrNetwork_InterfacePublisher_Start(DIRECTORY, text, &publisher, error, sizeof(error)), error);
    TEST_ASSERT_NOT_NULL(publisher);
    return publisher;
}

/* A reader knows only the endpoint file, so connect through it. */
static SZrNetworkStream connect_to_endpoint(void) {
    char *text = read_file(ENDPOINT_FILE);
    SZrNetworkEndpoint endpoint;
    SZrNetworkStream stream;
    TZrChar error[256] = {0};

    TEST_ASSERT_NOT_NULL(text);
    memset(&stream, 0, sizeof(stream));
    TEST_ASSERT_TRUE_MESSAGE(ZrNetwork_ParseEndpoint(text, &endpoint, error, sizeof(error)), error);
    TEST_ASSERT_TRUE_MESSAGE(
            ZrNetwork_StreamConnectLoopback(&endpoint, 5000U, &stream, error, sizeof(error)), error);
    free(text);
    return stream;
}

static char *request(const char *message, size_t capacity) {
    SZrNetworkStream stream = connect_to_endpoint();
    char *response = (char *)malloc(capacity + 1U);
    TZrSize used = 0U;
    TZrSize count = 0U;

    TEST_ASSERT_NOT_NULL(response);
    TEST_ASSERT_TRUE(ZrNetwork_StreamWrite(&stream, (const TZrByte *)message, strlen(message), ZR_NULL));
    while (used < capacity &&
           ZrNetwork_StreamRead(&stream, 5000U, (TZrByte *)response + used, capacity - used, &count)) {
        used += count;
    }
    response[used] = '\0';
    ZrNetwork_StreamClose(&stream);
    return response;
}

static void expect_response(const char *message, const char *expected) {
    char *response = request(message, 4096U);

    TEST_ASSERT_EQUAL_STRING(expected, response);
    free(response);
}

static void test_publishes_to_socket_and_file(void) {
    ZrNetworkInterfacePublisher *publisher = start(FIRST);
    TZrChar endpoint[128];
    TZrChar shortBuffer[4];

    TEST_ASSERT_TRUE(ZrNetwork_InterfacePublisher_GetEndpoint(publisher, endpoint, sizeof(endpoint)));
    TEST_ASSERT_EQUAL_INT(0, strncmp(endpoint, "127.0.0.1:", 10U));
    TEST_ASSERT_FALSE(ZrNetwork_InterfacePublisher_GetEndpoint(publisher, shortBuffer, sizeof(shortBuffer)));
    expect_file(ENDPOINT_FILE, endpoint);
    expect_file(CATALOG_FILE, FIRST);
    expect_response(ZR_NETWORK_INTERFACE_REQUEST, FIRST "\n");

    TEST_ASSERT_TRUE(ZrNetwork_InterfacePublisher_Update(publisher, SECOND));
    expect_response(ZR_NETWORK_INTERFACE_REQUEST, SECOND "\n");
    wait_for_file(CATALOG_FILE, SECOND);

    ZrNetwork_InterfacePublisher_Stop(publisher);
    TEST_ASSERT_NULL(read_file(ENDPOINT_FILE));
    expect_file(CATALOG_FILE, SECOND);
}

static void test_update_is_saved_before_stop_returns(void) {
    ZrNetworkInterfacePublisher *publisher = start(FIRST);

    TEST_ASSERT_TRUE(ZrNetwork_InterfacePublisher_Update(publisher, SECOND));
    ZrNetwork_InterfacePublisher_Stop(publisher);
    expect_file(CATALOG_FILE, SECOND);
}

static void test_other_requests_get_no_answer(void) {
    ZrNetworkInterfacePublisher *publisher = start(FIRST);
    SZrNetworkStream silent = connect_to_endpoint();

    expect_response("continue\n", "");
    expect_response("mani", "");
    expect_response(ZR_NETWORK_INTERFACE_REQUEST, FIRST "\n");
    ZrNetwork_StreamClose(&silent);
    ZrNetwork_InterfacePublisher_Stop(publisher);
}

static void test_retired_publisher_leaves_its_replacement_alone(void) {
    ZrNetworkInterfacePublisher *retired = start(FIRST);
    ZrNetworkInterfacePublisher *current = start(SECOND);

    TEST_ASSERT_TRUE(ZrNetwork_InterfacePublisher_Update(retired, "{\"retired\":true}"));
    ZrNetwork_InterfacePublisher_Stop(retired);
    expect_response(ZR_NETWORK_INTERFACE_REQUEST, SECOND "\n");
    expect_file(CATALOG_FILE, SECOND);
    ZrNetwork_InterfacePublisher_Stop(current);
    TEST_ASSERT_NULL(read_file(ENDPOINT_FILE));
}

static void test_large_text_survives_and_a_stalled_reader_does_not_block_stop(void) {
    const size_t length = 6U * 1024U * 1024U;
    char *text = (char *)malloc(length + 1U);
    char *response;
    ZrNetworkInterfacePublisher *publisher;
    SZrNetworkStream stalled;
    time_t began;

    TEST_ASSERT_NOT_NULL(text);
    for (size_t index = 0U; index < length; index++) {
        text[index] = (char)('a' + index % 23U);
    }
    text[length] = '\0';
    publisher = start(text);
    response = request(ZR_NETWORK_INTERFACE_REQUEST, length + 16U);
    TEST_ASSERT_EQUAL_size_t(length + 1U, strlen(response));
    TEST_ASSERT_EQUAL_INT(0, memcmp(text, response, length));
    free(response);
    free(text);

    stalled = connect_to_endpoint();
    TEST_ASSERT_TRUE(ZrNetwork_StreamWrite(&stalled,
                                           (const TZrByte *)ZR_NETWORK_INTERFACE_REQUEST,
                                           strlen(ZR_NETWORK_INTERFACE_REQUEST),
                                           ZR_NULL));
    test_sleep_ms(100U);
    began = time(NULL);
    ZrNetwork_InterfacePublisher_Stop(publisher);
    TEST_ASSERT_TRUE(time(NULL) - began < 10);
    ZrNetwork_StreamClose(&stalled);
}

static void test_rejects_unusable_input(void) {
    ZrNetworkInterfacePublisher *publisher = ZR_NULL;
    TZrChar error[256] = {0};

    TEST_ASSERT_FALSE(ZrNetwork_InterfacePublisher_Start(DIRECTORY, "", &publisher, error, sizeof(error)));
    TEST_ASSERT_NULL(publisher);
    TEST_ASSERT_TRUE(error[0] != '\0');
    TEST_ASSERT_FALSE(ZrNetwork_InterfacePublisher_Start("", FIRST, &publisher, ZR_NULL, 0U));
    TEST_ASSERT_FALSE(ZrNetwork_InterfacePublisher_Start(DIRECTORY, FIRST, ZR_NULL, ZR_NULL, 0U));
    TEST_ASSERT_NULL(read_file(ENDPOINT_FILE));

    publisher = start(FIRST);
    TEST_ASSERT_FALSE(ZrNetwork_InterfacePublisher_Update(publisher, ""));
    TEST_ASSERT_FALSE(ZrNetwork_InterfacePublisher_Update(ZR_NULL, FIRST));
    expect_response(ZR_NETWORK_INTERFACE_REQUEST, FIRST "\n");
    ZrNetwork_InterfacePublisher_Stop(publisher);
    ZrNetwork_InterfacePublisher_Stop(ZR_NULL);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_publishes_to_socket_and_file);
    RUN_TEST(test_update_is_saved_before_stop_returns);
    RUN_TEST(test_other_requests_get_no_answer);
    RUN_TEST(test_retired_publisher_leaves_its_replacement_alone);
    RUN_TEST(test_large_text_survives_and_a_stalled_reader_does_not_block_stop);
    RUN_TEST(test_rejects_unusable_input);
    return UNITY_END();
}
