#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "zr_vm_lib_system/data_providers.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cJSON/cJSON.h"
#include "zr_vm_common/zr_os_random.h"
#include "zr_vm_core/exception.h"
#include "zr_vm_core/utf8.h"
#include "zr_vm_core/value.h"

static TZrBool clock_read(ZrLibCallContext *c, SZrTypeValue *v, int wall) {
    int64_t ms;
#if defined(_WIN32)
    if (wall) {
        FILETIME ft;
        ULARGE_INTEGER ticks;
        GetSystemTimeAsFileTime(&ft);
        ticks.HighPart = ft.dwHighDateTime;
        ticks.LowPart = ft.dwLowDateTime;
        ms = (int64_t) (ticks.QuadPart / 10000) - INT64_C(11644473600000);
    } else
        ms = (int64_t) GetTickCount64();
#else
    struct timespec ts;
    if (clock_gettime(wall ? CLOCK_REALTIME : CLOCK_MONOTONIC, &ts))
        return ZR_FALSE;
    ms = (int64_t) ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
    ZrLib_Value_SetInt(c->state, v, ms);
    return ZR_TRUE;
}
static TZrBool wall(ZrLibCallContext *c, SZrTypeValue *v) { return clock_read(c, v, 1); }
static TZrBool mono(ZrLibCallContext *c, SZrTypeValue *v) { return clock_read(c, v, 0); }
static TZrBool next_random(ZrLibCallContext *c, SZrTypeValue *v) {
    TZrInt64 seed;
    if (!ZrLib_CallContext_ReadInt(c, 0, &seed))
        return ZR_FALSE;
    if (seed < 1 || seed >= 2147483647)
        ZrLib_CallContext_RaiseTypeError(c, 0, "seed in [1, 2147483646]");
    ZrLib_Value_SetInt(c->state, v, (seed * 48271) % 2147483647);
    return ZR_TRUE;
}
/* Pins the output array while pushes can collect. All C allocations survive VM throws for cleanup. */
typedef enum {
    BYTES,
    UTF8_ENCODE,
    UTF16_ENCODE,
    UTF8_DECODE,
    UTF16_DECODE,
    JSON_COMPACT,
    JSON_MEMBER,
    JSON_QUOTE
} DataOp;
typedef struct {
    ZrLibCallContext *c;
    SZrTypeValue *v;
    DataOp op;
    unsigned char *buf;
    size_t n;
    ZrLibTempValueRoot root;
    cJSON *tree;
    char *printed;
    TZrBool ok;
} Data;
static void oom(SZrState *s) { ZrCore_Exception_Throw(s, ZR_THREAD_STATUS_MEMORY_ERROR); }
static void invalid(Data *d, const char *why) { ZrLib_CallContext_RaiseTypeError(d->c, 0, why); }
static void reserve(Data *d, size_t n) {
    d->buf = malloc(n ? n : 1);
    if (!d->buf)
        oom(d->c->state);
}
static int octet(Data *d, SZrObject *array, size_t i) {
    const SZrTypeValue *x = ZrLib_Array_Get(d->c->state, array, i);
    if (!x)
        invalid(d, "integer byte array");
    switch (x->type) {
        case ZR_VALUE_TYPE_INT8:
        case ZR_VALUE_TYPE_INT16:
        case ZR_VALUE_TYPE_INT32:
        case ZR_VALUE_TYPE_INT64:
            if (x->value.nativeObject.nativeInt64 < 0 || x->value.nativeObject.nativeInt64 > 255)
                break;
            return (int) x->value.nativeObject.nativeInt64;
        case ZR_VALUE_TYPE_UINT8:
        case ZR_VALUE_TYPE_UINT16:
        case ZR_VALUE_TYPE_UINT32:
        case ZR_VALUE_TYPE_UINT64:
            if (x->value.nativeObject.nativeUInt64 > 255)
                break;
            return (int) x->value.nativeObject.nativeUInt64;
        default:
            break;
    }
    invalid(d, "integer bytes in [0,255]");
    return 0;
}
static void array_result(Data *d) {
    SZrState *s = d->c->state;
    if (!ZrLib_TempValueRoot_Begin(s, &d->root))
        oom(s);
    SZrObject *a = ZrLib_Array_New(s);
    if (!a || !ZrLib_TempValueRoot_SetObject(&d->root, a, ZR_VALUE_TYPE_ARRAY))
        oom(s);
    for (size_t i = 0; i < d->n; i++) {
        SZrTypeValue x = {0};
        ZrLib_Value_SetInt(s, &x, d->buf[i]);
        a = (SZrObject *) ZrCore_Value_GetRawObject(ZrLib_TempValueRoot_Value(&d->root));
        if (!ZrLib_Array_PushValue(s, a, &x))
            oom(s);
    }
    *d->v = *ZrLib_TempValueRoot_Value(&d->root);
}
static void unit(Data *d, uint32_t x) {
    d->buf[d->n++] = (unsigned char) x;
    d->buf[d->n++] = (unsigned char) (x >> 8);
}
static void encode(Data *d, const char *p, size_t n) {
    if (!ZrCore_Utf8_IsValid((char *) p, n))
        invalid(d, "valid Unicode string");
    if (d->op == UTF8_ENCODE) {
        reserve(d, n);
        memcpy(d->buf, p, n);
        d->n = n;
    } else {
        if (n > SIZE_MAX / 2)
            oom(d->c->state);
        reserve(d, n * 2);
        for (size_t i = 0; i < n;) {
            TZrUInt32 cp;
            TZrSize step;
            if (!ZrCore_Utf8_DecodeCodePoint((char *) p + i, n - i, &cp, &step))
                invalid(d, "valid UTF-8");
            i += step;
            if (cp > 0xffff) {
                cp -= 0x10000;
                unit(d, 0xd800 + (cp >> 10));
                unit(d, 0xdc00 + (cp & 1023));
            } else
                unit(d, cp);
        }
    }
    array_result(d);
}
static void decode(Data *d) {
    SZrObject *a;
    if (!ZrLib_CallContext_ReadArray(d->c, 0, &a))
        return;
    size_t n = ZrLib_Array_Length(a);
    if (n > SIZE_MAX / 2)
        oom(d->c->state);
    reserve(d, n * 2);
    if (d->op == UTF8_DECODE) {
        for (size_t i = 0; i < n; i++)
            d->buf[d->n++] = (unsigned char) octet(d, a, i);
        if (!ZrCore_Utf8_IsValid((char *) d->buf, n))
            invalid(d, "valid UTF-8 bytes");
    } else {
        if (n % 2)
            invalid(d, "even number of UTF-16LE bytes");
        for (size_t i = 0; i < n;) {
            unsigned cp = octet(d, a, i) | (octet(d, a, i + 1) << 8);
            i += 2;
            if (cp >= 0xd800 && cp <= 0xdbff) {
                if (i == n)
                    invalid(d, "paired UTF-16 surrogates");
                unsigned lo = octet(d, a, i) | (octet(d, a, i + 1) << 8);
                i += 2;
                if (lo < 0xdc00 || lo > 0xdfff)
                    invalid(d, "paired UTF-16 surrogates");
                cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
            } else if (cp >= 0xdc00 && cp <= 0xdfff)
                invalid(d, "paired UTF-16 surrogates");
            char bytes[ZR_STRING_UTF8_SIZE];
            TZrSize k;
            if (!ZrCore_Utf8_EncodeCodePoint(cp, bytes, &k))
                invalid(d, "valid Unicode scalar");
            memcpy(d->buf + d->n, bytes, k);
            d->n += k;
        }
    }
    SZrString *str = ZrCore_String_Create(d->c->state, (char *) d->buf, d->n);
    if (!str)
        oom(d->c->state);
    ZrLib_Value_SetStringObject(d->c->state, d->v, str);
}
/* cJSON stores NUL-terminated values. Reject escapes it would silently truncate. */
static TZrBool escaped_nul(const char *p, size_t n) {
    for (size_t i = 0; i + 1 < n; i++)
        if (p[i] == '\\') {
            i++;
            if (n - i >= 5 && !memcmp(p + i, "u0000", 5))
                return ZR_TRUE;
        }
    return ZR_FALSE;
}
static void operation(SZrState *s, TZrPtr context) {
    Data *d = context;
    if (d->op == BYTES) {
        TZrInt64 n;
        if (!ZrLib_CallContext_ReadInt(d->c, 0, &n))
            return;
        if (n < 0 || (TZrUInt64) n > UINT32_MAX)
            invalid(d, "nonnegative byte count <= UINT32_MAX");
        d->n = (size_t) n;
        reserve(d, d->n);
        if (n && !zr_os_random(d->buf, d->n))
            ZrCore_Exception_Throw(s, ZR_THREAD_STATUS_RUNTIME_ERROR);
        array_result(d);
    } else if (d->op == UTF8_DECODE || d->op == UTF16_DECODE)
        decode(d);
    else {
        SZrString *text;
        if (!ZrLib_CallContext_ReadString(d->c, 0, &text))
            return;
        size_t n = ZrCore_String_GetByteLength(text);
        const char *p = ZrCore_String_GetNativeString(text);
        if (d->op == UTF8_ENCODE || d->op == UTF16_ENCODE)
            encode(d, p, n);
        else {
            if (memchr(p, 0, n) || !ZrCore_Utf8_IsValid((char *) p, n))
                invalid(d, "UTF-8 text without NUL");
            if (d->op == JSON_QUOTE) {
                d->tree = cJSON_CreateString(p);
                if (!d->tree)
                    oom(s);
            } else {
                if (escaped_nul(p, n))
                    invalid(d, "JSON without escaped NUL");
                d->tree = cJSON_ParseWithOpts(p, NULL, 1);
                if (!d->tree)
                    invalid(d, "JSON document");
            }
            cJSON *item = d->tree;
            if (d->op == JSON_MEMBER) {
                SZrString *key;
                if (!ZrLib_CallContext_ReadString(d->c, 1, &key))
                    return;
                const char *name = ZrCore_String_GetNativeString(key);
                if (memchr(name, 0, ZrCore_String_GetByteLength(key)))
                    ZrLib_CallContext_RaiseTypeError(d->c, 1, "key without NUL");
                item = cJSON_GetObjectItemCaseSensitive(item, name);
                if (!item) {
                    ZrLib_Value_SetNull(d->v);
                    d->ok = ZR_TRUE;
                    return;
                }
            }
            d->printed = cJSON_PrintUnformatted(item);
            if (!d->printed)
                oom(s);
            ZrLib_Value_SetString(s, d->v, d->printed);
        }
    }
    d->ok = ZR_TRUE;
}
static TZrBool run(ZrLibCallContext *c, SZrTypeValue *v, DataOp op) {
    Data d = {.c = c, .v = v, .op = op};
    EZrThreadStatus st = ZrCore_Exception_TryRun(c->state, operation, &d);
    ZrLib_TempValueRoot_End(&d.root);
    if (d.printed)
        cJSON_free(d.printed);
    cJSON_Delete(d.tree);
    free(d.buf);
    if (st != ZR_THREAD_STATUS_FINE)
        ZrCore_Exception_Throw(c->state, st);
    return d.ok;
}
#define WRAP(name, op)                                                                                                 \
    static TZrBool name(ZrLibCallContext *c, SZrTypeValue *v) { return run(c, v, op); }
WRAP(bytes, BYTES)
WRAP(enc8, UTF8_ENCODE) WRAP(enc16, UTF16_ENCODE) WRAP(dec8, UTF8_DECODE) WRAP(dec16, UTF16_DECODE)
        WRAP(compact, JSON_COMPACT) WRAP(member, JSON_MEMBER) WRAP(quote, JSON_QUOTE) static const
        ZrLibParameterDescriptor seed[] = {{"seed", "int"}},
                                 count[] = {{"count", "int"}}, str[] = {{"text", "string"}},
                                 arr[] = {{"bytes", "int[]"}}, field[] = {{"document", "string"}, {"key", "string"}};
static const ZrLibFunctionDescriptor clocks[] = {
        {"unixMilliseconds", 0, 0, wall, "int", "Unix epoch milliseconds."},
        {"monotonicMilliseconds", 0, 0, mono, "int", "Elapsed milliseconds from an unspecified origin."}};
static const ZrLibFunctionDescriptor randoms[] = {
        {"next", 1, 1, next_random, "int", "Reproducible Park–Miller step; feed the result back as the next seed.",
         seed, 1},
        {"secureBytes", 1, 1, bytes, "int[]", "System entropy; fails closed.", count, 1}};
static const ZrLibFunctionDescriptor encodings[] = {
        {"encodeUtf8", 1, 1, enc8, "int[]", "UTF-8 bytes.", str, 1},
        {"encodeUtf16LE", 1, 1, enc16, "int[]", "UTF-16LE bytes without BOM.", str, 1},
        {"decodeUtf8", 1, 1, dec8, "string", "Strict UTF-8 decode.", arr, 1},
        {"decodeUtf16LE", 1, 1, dec16, "string", "Strict UTF-16LE decode.", arr, 1}};
static const ZrLibFunctionDescriptor jsons[] = {
        {"compact", 1, 1, compact, "string", "Parse and serialize compact cJSON.", str, 1},
        {"member", 2, 2, member, "object", "Serialized value by key, or null when absent.", field, 2},
        {"quote", 1, 1, quote, "string", "Serialize a string as JSON.", str, 1}};
#define MODULE(fn, id, table)                                                                                          \
    const ZrLibModuleDescriptor *ZrSystem_##fn##_GetModule(void) {                                                     \
        static const ZrLibModuleDescriptor m = {.abiVersion = ZR_VM_NATIVE_PLUGIN_ABI_VERSION,                         \
                                                .moduleName = id,                                                      \
                                                .functions = table,                                                    \
                                                .functionCount = sizeof(table) / sizeof(table[0]),                     \
                                                .moduleVersion = "1.0.0",                                              \
                                                .minRuntimeAbi = ZR_VM_NATIVE_RUNTIME_ABI_VERSION};                    \
        return &m;                                                                                                     \
    }
MODULE(Clock, "zr.clock", clocks)
MODULE(Random, "zr.random", randoms) MODULE(Encoding, "zr.encoding", encodings) MODULE(Json, "zr.json", jsons)
