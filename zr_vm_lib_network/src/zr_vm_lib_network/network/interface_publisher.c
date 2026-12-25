//
// Loopback publication of a host's native interface description.
//

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <process.h>
#else
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200112L
#endif
#include <pthread.h>
#include <time.h>
#endif

#include "zr_vm_lib_network/interface_publisher.h"
#include "network_internal.h"
#include "zr_vm_library/file.h"
#include "zr_vm_library/native_interface.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ZR_INTERFACE_PUBLISHER_POLL_MS 50U
#define ZR_INTERFACE_PUBLISHER_REQUEST_MS 250U
#define ZR_INTERFACE_PUBLISHER_RESPONSE_MS 2000U
#define ZR_INTERFACE_PUBLISHER_IDLE_MS 2U
#define ZR_INTERFACE_PUBLISHER_RETRY_MS 1000U
#define ZR_INTERFACE_PUBLISHER_ENDPOINT_CAPACITY (ZR_NETWORK_ENDPOINT_TEXT_CAPACITY + 16U)

#if defined(_WIN32)
typedef CRITICAL_SECTION ZrInterfacePublisherLock;
typedef HANDLE ZrInterfacePublisherThread;
#else
typedef pthread_mutex_t ZrInterfacePublisherLock;
typedef pthread_t ZrInterfacePublisherThread;
#endif

/* The service thread holds a reference while it sends or saves, so Update never waits for a slow client. */
typedef struct ZrInterfacePublisherText {
    TZrChar *bytes;
    TZrSize length;
    TZrUInt32 references;
} ZrInterfacePublisherText;

struct ZrNetworkInterfacePublisher {
    SZrNetworkListener listener;
    ZrInterfacePublisherLock lock;
    ZrInterfacePublisherThread thread;
    /* Guarded by lock. */
    ZrInterfacePublisherText *text;
    TZrBool stopping;
    TZrBool savePending;
    /* Fixed before the thread starts. */
    TZrChar endpointPath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar catalogPath[ZR_LIBRARY_MAX_PATH_LENGTH];
    TZrChar endpoint[ZR_INTERFACE_PUBLISHER_ENDPOINT_CAPACITY];
};

static void interface_publisher_lock(ZrNetworkInterfacePublisher *publisher) {
#if defined(_WIN32)
    EnterCriticalSection(&publisher->lock);
#else
    (void)pthread_mutex_lock(&publisher->lock);
#endif
}

static void interface_publisher_unlock(ZrNetworkInterfacePublisher *publisher) {
#if defined(_WIN32)
    LeaveCriticalSection(&publisher->lock);
#else
    (void)pthread_mutex_unlock(&publisher->lock);
#endif
}

static void interface_publisher_idle(void) {
#if defined(_WIN32)
    Sleep(ZR_INTERFACE_PUBLISHER_IDLE_MS);
#else
    struct timespec delay = {0, ZR_INTERFACE_PUBLISHER_IDLE_MS * 1000000L};

    (void)nanosleep(&delay, ZR_NULL);
#endif
}

static void interface_publisher_error(TZrChar *buffer, TZrSize bufferSize, const TZrChar *message) {
    if (buffer != ZR_NULL && bufferSize > 0U) {
        snprintf(buffer, bufferSize, "%s", message);
    }
}

static ZrInterfacePublisherText *interface_publisher_text_new(const TZrChar *text) {
    ZrInterfacePublisherText *copy;
    TZrSize length = text != ZR_NULL ? strlen(text) : 0U;

    if (length == 0U || length > ZR_LIBRARY_NATIVE_INTERFACE_MAX_BYTES) {
        return ZR_NULL;
    }
    copy = (ZrInterfacePublisherText *)malloc(sizeof(*copy));
    if (copy == ZR_NULL) {
        return ZR_NULL;
    }
    copy->bytes = (TZrChar *)malloc(length + 1U);
    if (copy->bytes == ZR_NULL) {
        free(copy);
        return ZR_NULL;
    }
    memcpy(copy->bytes, text, length + 1U);
    copy->length = length;
    copy->references = 1U;
    return copy;
}

/* Reference counts change only under the publisher lock. */
static void interface_publisher_text_release(ZrInterfacePublisherText *text) {
    if (text != ZR_NULL && --text->references == 0U) {
        free(text->bytes);
        free(text);
    }
}

static ZrInterfacePublisherText *interface_publisher_borrow_text(ZrNetworkInterfacePublisher *publisher) {
    ZrInterfacePublisherText *text;

    interface_publisher_lock(publisher);
    text = publisher->text;
    text->references++;
    interface_publisher_unlock(publisher);
    return text;
}

static void interface_publisher_return_text(ZrNetworkInterfacePublisher *publisher, ZrInterfacePublisherText *text) {
    interface_publisher_lock(publisher);
    interface_publisher_text_release(text);
    interface_publisher_unlock(publisher);
}

static TZrBool interface_publisher_file_equals(const TZrChar *path, const TZrChar *text, TZrSize length) {
    TZrChar chunk[4096];
    TZrSize offset = 0U;
    TZrBool equal = ZR_TRUE;
    FILE *file = fopen(path, "rb");

    if (file == ZR_NULL) {
        return ZR_FALSE;
    }
    while (equal) {
        TZrSize count = fread(chunk, 1U, sizeof(chunk), file);

        if (count == 0U) {
            break;
        }
        equal = count <= length - offset && memcmp(chunk, text + offset, count) == 0;
        offset += count;
    }
    equal = equal && !ferror(file) && offset == length;
    fclose(file);
    return equal;
}

static TZrBool interface_publisher_owns_directory(const ZrNetworkInterfacePublisher *publisher) {
    return interface_publisher_file_equals(
            publisher->endpointPath, publisher->endpoint, strlen(publisher->endpoint));
}

/* An unchanged file is left alone, so file watchers stay quiet. */
static TZrBool interface_publisher_save(const ZrNetworkInterfacePublisher *publisher,
                                        const ZrInterfacePublisherText *text) {
    return interface_publisher_file_equals(publisher->catalogPath, text->bytes, text->length) ||
           ZrLibrary_NativeInterface_WriteFile(publisher->catalogPath, text->bytes);
}

/* Returns true when nothing is left to save. A newer publisher may own the directory; its file must stay. */
static TZrBool interface_publisher_flush(ZrNetworkInterfacePublisher *publisher) {
    ZrInterfacePublisherText *text;
    TZrBool pending;
    TZrBool saved;

    interface_publisher_lock(publisher);
    pending = publisher->savePending;
    publisher->savePending = ZR_FALSE;
    interface_publisher_unlock(publisher);
    if (!pending) {
        return ZR_TRUE;
    }

    text = interface_publisher_borrow_text(publisher);
    saved = interface_publisher_owns_directory(publisher) && interface_publisher_save(publisher, text);
    interface_publisher_return_text(publisher, text);
    if (!saved) {
        interface_publisher_lock(publisher);
        publisher->savePending = ZR_TRUE;
        interface_publisher_unlock(publisher);
    }
    return saved;
}

static void interface_publisher_respond(ZrNetworkInterfacePublisher *publisher, SZrNetworkStream *stream) {
    const TZrSize requestLength = sizeof(ZR_NETWORK_INTERFACE_REQUEST) - 1U;
    TZrByte request[sizeof(ZR_NETWORK_INTERFACE_REQUEST) - 1U];
    TZrUInt64 deadline = zr_network_now_ms() + ZR_INTERFACE_PUBLISHER_REQUEST_MS;
    TZrSize received = 0U;
    ZrInterfacePublisherText *text;

    while (received < requestLength) {
        TZrUInt64 now = zr_network_now_ms();
        TZrSize count = 0U;

        if (now >= deadline || !ZrNetwork_StreamRead(stream,
                                                     (TZrUInt32)(deadline - now),
                                                     request + received,
                                                     requestLength - received,
                                                     &count)) {
            return;
        }
        received += count;
    }
    if (memcmp(request, ZR_NETWORK_INTERFACE_REQUEST, requestLength) != 0) {
        return;
    }

    text = interface_publisher_borrow_text(publisher);
    if (ZrNetwork_StreamWriteTimed(
                stream, (const TZrByte *)text->bytes, text->length, ZR_INTERFACE_PUBLISHER_RESPONSE_MS)) {
        (void)ZrNetwork_StreamWriteTimed(stream, (const TZrByte *)"\n", 1U, ZR_INTERFACE_PUBLISHER_RESPONSE_MS);
    }
    interface_publisher_return_text(publisher, text);
}

static void interface_publisher_run(ZrNetworkInterfacePublisher *publisher) {
    TZrUInt64 retryAt = 0U;

    for (;;) {
        SZrNetworkStream stream;
        TZrBool stopping;

        interface_publisher_lock(publisher);
        stopping = publisher->stopping;
        interface_publisher_unlock(publisher);
        if (stopping || zr_network_now_ms() >= retryAt) {
            retryAt = interface_publisher_flush(publisher)
                              ? 0U
                              : zr_network_now_ms() + ZR_INTERFACE_PUBLISHER_RETRY_MS;
        }
        if (stopping) {
            return;
        }
        if (ZrNetwork_ListenerAccept(&publisher->listener, ZR_INTERFACE_PUBLISHER_POLL_MS, &stream)) {
            interface_publisher_respond(publisher, &stream);
            ZrNetwork_StreamClose(&stream);
        } else {
            /* A listener error returns at once. Do not spin on it. */
            interface_publisher_idle();
        }
    }
}

#if defined(_WIN32)
static unsigned __stdcall interface_publisher_entry(void *argument) {
    interface_publisher_run((ZrNetworkInterfacePublisher *)argument);
    return 0U;
}
#else
static void *interface_publisher_entry(void *argument) {
    interface_publisher_run((ZrNetworkInterfacePublisher *)argument);
    return ZR_NULL;
}
#endif

static TZrBool interface_publisher_start_thread(ZrNetworkInterfacePublisher *publisher) {
#if defined(_WIN32)
    publisher->thread = (HANDLE)_beginthreadex(ZR_NULL, 0U, interface_publisher_entry, publisher, 0U, ZR_NULL);
    return publisher->thread != ZR_NULL;
#else
    return pthread_create(&publisher->thread, ZR_NULL, interface_publisher_entry, publisher) == 0;
#endif
}

static TZrBool interface_publisher_set_paths(ZrNetworkInterfacePublisher *publisher, const TZrChar *directory) {
    TZrChar root[ZR_LIBRARY_MAX_PATH_LENGTH];

    /* Absolute paths keep the files in place if the host changes its working directory. */
    if (directory == ZR_NULL || directory[0] == '\0' ||
        !ZrLibrary_File_NormalizePath((TZrNativeString)directory, root, sizeof(root)) ||
        strlen(root) + sizeof(ZR_NETWORK_INTERFACE_CATALOG_FILE) + 1U > ZR_LIBRARY_MAX_PATH_LENGTH) {
        return ZR_FALSE;
    }
    ZrLibrary_File_PathJoin(root, ZR_NETWORK_INTERFACE_ENDPOINT_FILE, publisher->endpointPath);
    ZrLibrary_File_PathJoin(root, ZR_NETWORK_INTERFACE_CATALOG_FILE, publisher->catalogPath);
    return ZR_TRUE;
}

static void interface_publisher_remove_endpoint(const ZrNetworkInterfacePublisher *publisher) {
    if (interface_publisher_owns_directory(publisher)) {
        (void)remove(publisher->endpointPath);
    }
}

static void interface_publisher_free(ZrNetworkInterfacePublisher *publisher) {
    ZrNetwork_ListenerClose(&publisher->listener);
    interface_publisher_text_release(publisher->text);
#if defined(_WIN32)
    DeleteCriticalSection(&publisher->lock);
#else
    (void)pthread_mutex_destroy(&publisher->lock);
#endif
    free(publisher);
}

TZrBool ZrNetwork_InterfacePublisher_Start(const TZrChar *directory,
                                           const TZrChar *text,
                                           ZrNetworkInterfacePublisher **outPublisher,
                                           TZrChar *errorBuffer,
                                           TZrSize errorBufferSize) {
    SZrNetworkEndpoint requested;
    ZrNetworkInterfacePublisher *publisher;

    if (outPublisher == ZR_NULL) {
        interface_publisher_error(errorBuffer, errorBufferSize, "interface publisher output is null");
        return ZR_FALSE;
    }
    *outPublisher = ZR_NULL;
    publisher = (ZrNetworkInterfacePublisher *)calloc(1U, sizeof(*publisher));
    if (publisher == ZR_NULL) {
        interface_publisher_error(errorBuffer, errorBufferSize, "failed to allocate interface publisher");
        return ZR_FALSE;
    }
#if defined(_WIN32)
    InitializeCriticalSection(&publisher->lock);
#else
    if (pthread_mutex_init(&publisher->lock, ZR_NULL) != 0) {
        free(publisher);
        interface_publisher_error(errorBuffer, errorBufferSize, "failed to initialize interface publisher lock");
        return ZR_FALSE;
    }
#endif

    publisher->text = interface_publisher_text_new(text);
    if (publisher->text == ZR_NULL) {
        interface_publisher_error(errorBuffer, errorBufferSize, "interface description is empty or too large");
        interface_publisher_free(publisher);
        return ZR_FALSE;
    }
    if (!interface_publisher_set_paths(publisher, directory)) {
        interface_publisher_error(errorBuffer, errorBufferSize, "interface directory is not a usable path");
        interface_publisher_free(publisher);
        return ZR_FALSE;
    }
    memset(&requested, 0, sizeof(requested));
    snprintf(requested.host, sizeof(requested.host), "%s", "127.0.0.1");
    if (!ZrNetwork_ListenerOpenLoopback(&requested, &publisher->listener, errorBuffer, errorBufferSize)) {
        interface_publisher_free(publisher);
        return ZR_FALSE;
    }
    if (!ZrNetwork_FormatEndpoint(
                &publisher->listener.endpoint, publisher->endpoint, sizeof(publisher->endpoint)) ||
        !interface_publisher_save(publisher, publisher->text) ||
        !ZrLibrary_NativeInterface_WriteFile(publisher->endpointPath, publisher->endpoint)) {
        interface_publisher_error(errorBuffer, errorBufferSize, "failed to write interface publication files");
        interface_publisher_free(publisher);
        return ZR_FALSE;
    }
    if (!interface_publisher_start_thread(publisher)) {
        interface_publisher_error(errorBuffer, errorBufferSize, "failed to start interface publisher thread");
        interface_publisher_remove_endpoint(publisher);
        interface_publisher_free(publisher);
        return ZR_FALSE;
    }
    *outPublisher = publisher;
    return ZR_TRUE;
}

TZrBool ZrNetwork_InterfacePublisher_Update(ZrNetworkInterfacePublisher *publisher, const TZrChar *text) {
    ZrInterfacePublisherText *replacement;

    if (publisher == ZR_NULL) {
        return ZR_FALSE;
    }
    replacement = interface_publisher_text_new(text);
    if (replacement == ZR_NULL) {
        return ZR_FALSE;
    }
    interface_publisher_lock(publisher);
    interface_publisher_text_release(publisher->text);
    publisher->text = replacement;
    publisher->savePending = ZR_TRUE;
    interface_publisher_unlock(publisher);
    return ZR_TRUE;
}

TZrBool ZrNetwork_InterfacePublisher_GetEndpoint(const ZrNetworkInterfacePublisher *publisher,
                                                 TZrChar *buffer,
                                                 TZrSize bufferSize) {
    TZrSize length = publisher != ZR_NULL ? strlen(publisher->endpoint) : 0U;

    if (length == 0U || buffer == ZR_NULL || bufferSize <= length) {
        return ZR_FALSE;
    }
    memcpy(buffer, publisher->endpoint, length + 1U);
    return ZR_TRUE;
}

void ZrNetwork_InterfacePublisher_Stop(ZrNetworkInterfacePublisher *publisher) {
    if (publisher == ZR_NULL) {
        return;
    }
    interface_publisher_lock(publisher);
    publisher->stopping = ZR_TRUE;
    interface_publisher_unlock(publisher);
#if defined(_WIN32)
    (void)WaitForSingleObject(publisher->thread, INFINITE);
    CloseHandle(publisher->thread);
#else
    (void)pthread_join(publisher->thread, ZR_NULL);
#endif
    interface_publisher_remove_endpoint(publisher);
    interface_publisher_free(publisher);
}
