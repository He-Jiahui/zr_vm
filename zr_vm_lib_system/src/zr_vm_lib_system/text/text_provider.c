#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
/* zr.text uses Unicode scalar indices and length-bearing UTF-8 throughout. */
#include "zr_vm_lib_system/text_provider.h"
#include <errno.h>
#include <float.h>
#include <inttypes.h>
#include <locale.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "zr_vm_core/exception.h"
#include "zr_vm_core/string_builder.h"
#include "zr_vm_core/utf8.h"
#include "zr_vm_core/value.h"
#if defined(__APPLE__)
#include <xlocale.h>
#endif

typedef enum { SLICE, SEARCH, PREFIX, SUFFIX, TRIM, LOWER, UPPER, SPLIT, JOIN, FORMAT, FINISH } Operation;
typedef struct {
    ZrLibCallContext *call;
    SZrTypeValue *result;
    Operation op;
    SZrStringBuilder source, delimiter, output;
    ZrLibTempValueRoot arrayRoot, elementRoot;
    TZrBool ok;
} TextCall;

static void oom(SZrState *state) { ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_MEMORY_ERROR); }
static void append(SZrStringBuilder *b, const char *bytes, size_t size) {
    if (size && !ZrCore_StringBuilder_AppendNative(b, bytes, size))
        oom(b->state);
}
static void read_text(TextCall *t, size_t index, SZrStringBuilder *b) {
    SZrString *value;
    if (!ZrLib_CallContext_ReadString(t->call, index, &value))
        return;
    append(b, ZrCore_String_GetNativeString(value), ZrCore_String_GetByteLength(value));
    if (b->length && !ZrCore_Utf8_IsValid(b->data, b->length))
        ZrLib_CallContext_RaiseTypeError(t->call, index, "valid UTF-8 string");
}
static void publish(TextCall *t) {
    SZrString *s = ZrCore_String_Create(t->call->state, t->output.length ? t->output.data : "", t->output.length);
    if (!s)
        oom(t->call->state);
    ZrLib_Value_SetStringObject(t->call->state, t->result, s);
}
static TZrBool whitespace(TZrUInt32 cp) {
    return (cp >= 9 && cp <= 13) || cp == 32 || cp == 0x85 || cp == 0xa0 || cp == 0x1680 ||
           (cp >= 0x2000 && cp <= 0x200a) || cp == 0x2028 || cp == 0x2029 || cp == 0x202f || cp == 0x205f ||
           cp == 0x3000;
}
static void push_piece(TextCall *t, const char *bytes, size_t length) {
    SZrState *state = t->call->state;
    SZrString *s = ZrCore_String_Create(state, (char *) bytes, length);
    if (!s)
        oom(state);
    ZrLib_Value_SetStringObject(state, ZrLib_TempValueRoot_Value(&t->elementRoot), s);
    SZrObject *array = (SZrObject *) ZrCore_Value_GetRawObject(ZrLib_TempValueRoot_Value(&t->arrayRoot));
    if (!ZrLib_Array_PushValue(state, array, ZrLib_TempValueRoot_Value(&t->elementRoot)))
        oom(state);
}
static SZrObject *parts(TextCall *t) {
    if (t->op != FINISH) {
        SZrObject *array = NULL;
        ZrLib_CallContext_ReadArray(t->call, 1, &array);
        return array;
    }
    SZrTypeValue *self = ZrLib_CallContext_Self(t->call);
    if (!self || !self->value.object)
        return NULL;
    const SZrTypeValue *chunks =
            ZrLib_Object_GetFieldCString(t->call->state, (SZrObject *) self->value.object, "chunks");
    return chunks && chunks->type == ZR_VALUE_TYPE_ARRAY ? (SZrObject *) chunks->value.object : NULL;
}
static void array_item(TextCall *t, size_t index) {
    SZrObject *array = parts(t);
    if (!array)
        ZrLib_CallContext_RaiseTypeError(t->call, 1, "string array");
    const SZrTypeValue *value = ZrLib_Array_Get(t->call->state, array, index);
    if (!value || !ZR_VALUE_IS_TYPE_STRING(value->type))
        ZrLib_CallContext_RaiseTypeError(t->call, 1, "array of strings");
    SZrString *s = (SZrString *) ZrCore_Value_GetRawObject(value);
    append(&t->output, ZrCore_String_GetNativeString(s), ZrCore_String_GetByteLength(s));
}
static void apply(SZrState *state, TZrPtr data) {
    TextCall *t = data;
    if (!ZrCore_StringBuilder_Init(state, &t->source, 0) || !ZrCore_StringBuilder_Init(state, &t->delimiter, 0) ||
        !ZrCore_StringBuilder_Init(state, &t->output, 0))
        oom(state);
    if (t->op != FINISH)
        read_text(t, 0, &t->source);
    char *src = t->source.length ? t->source.data : "";
    size_t n = t->source.length;
    if (t->op == SLICE) {
        TZrInt64 start, end;
        if (!ZrLib_CallContext_ReadInt(t->call, 1, &start) || !ZrLib_CallContext_ReadInt(t->call, 2, &end))
            return;
        size_t a, b, length;
        if (!ZrCore_Utf8_CountCodePoints(src, n, &length) || start < 0 || end < start || (TZrUInt64) end > length)
            ZrLib_CallContext_RaiseTypeError(t->call, 1, "0 <= start <= end <= string length");
        if (!ZrCore_Utf8_CodePointCountToByteOffset(src, n, (size_t) start, &a) ||
            !ZrCore_Utf8_CodePointCountToByteOffset(src, n, (size_t) end, &b))
            return;
        append(&t->output, src + a, b - a);
        publish(t);
    } else if (t->op == SEARCH || t->op == SPLIT || t->op == PREFIX || t->op == SUFFIX) {
        read_text(t, 1, &t->delimiter);
        const char *sep = t->delimiter.length ? t->delimiter.data : "";
        size_t m = t->delimiter.length;
        if (t->op == PREFIX || t->op == SUFFIX) {
            ZrLib_Value_SetBool(state, t->result, m <= n && !memcmp(src + (t->op == PREFIX ? 0 : n - m), sep, m));
        } else if (t->op == SEARCH) {
            TZrInt64 found = -1, scalar = 0;
            for (size_t at = 0; m <= n - at;) {
                if (!memcmp(src + at, sep, m)) {
                    found = scalar;
                    break;
                }
                if (at == n)
                    break;
                size_t step;
                if (!ZrCore_Utf8_DecodeCodePoint(src + at, n - at, NULL, &step))
                    return;
                at += step;
                ++scalar;
            }
            ZrLib_Value_SetInt(state, t->result, found);
        } else {
            if (!m)
                ZrLib_CallContext_RaiseTypeError(t->call, 1, "non-empty delimiter");
            if (!ZrLib_TempValueRoot_Begin(state, &t->arrayRoot) || !ZrLib_TempValueRoot_Begin(state, &t->elementRoot))
                oom(state);
            SZrObject *array = ZrLib_Array_New(state);
            if (!array || !ZrLib_TempValueRoot_SetObject(&t->arrayRoot, array, ZR_VALUE_TYPE_ARRAY))
                oom(state);
            size_t start = 0, at = 0;
            while (m <= n - at) {
                if (!memcmp(src + at, sep, m)) {
                    push_piece(t, src + start, at - start);
                    at += m;
                    start = at;
                } else
                    ++at;
            }
            push_piece(t, src + start, n - start);
            *t->result = *ZrLib_TempValueRoot_Value(&t->arrayRoot);
        }
    } else if (t->op == TRIM || t->op == LOWER || t->op == UPPER) {
        size_t first = n, end = n;
        for (size_t at = 0; at < n;) {
            TZrUInt32 cp;
            size_t step;
            if (!ZrCore_Utf8_DecodeCodePoint(src + at, n - at, &cp, &step))
                return;
            if (t->op == TRIM) {
                if (!whitespace(cp)) {
                    if (first == n)
                        first = at;
                    end = at + step;
                }
            } else {
                char bytes[ZR_STRING_UTF8_SIZE];
                size_t count;
                if (!ZrCore_Utf8_EncodeCodePoint(ZrCore_Utf8_SimpleCase(cp, t->op == UPPER), bytes, &count))
                    return;
                append(&t->output, bytes, count);
            }
            at += step;
        }
        if (t->op == TRIM)
            append(&t->output, src + first, end - first);
        publish(t);
    } else {
        SZrObject *array = parts(t);
        if (!array)
            return;
        size_t size = ZrLib_Array_Length(array);
        if (t->op == JOIN || t->op == FINISH) {
            for (size_t i = 0; i < size; ++i) {
                if (i)
                    append(&t->output, src, n);
                array_item(t, i);
            }
        } else {
            for (size_t at = 0; at < n;) {
                char c = src[at++];
                if (c != '{' && c != '}') {
                    append(&t->output, &c, 1);
                    continue;
                }
                if (at < n && src[at] == c) {
                    ++at;
                    append(&t->output, &c, 1);
                    continue;
                }
                if (c == '}' || at == n || src[at] < '0' || src[at] > '9')
                    ZrLib_CallContext_RaiseTypeError(t->call, 0, "format with {index}, {{ or }}");
                size_t index = 0;
                while (at < n && src[at] >= '0' && src[at] <= '9') {
                    unsigned digit = (unsigned) (src[at++] - '0');
                    if (index > (SIZE_MAX - digit) / 10)
                        ZrLib_CallContext_RaiseTypeError(t->call, 0, "valid format index");
                    index = index * 10 + digit;
                }
                if (at == n || src[at++] != '}' || index >= size)
                    ZrLib_CallContext_RaiseTypeError(t->call, 0, "format index in range");
                array_item(t, index);
            }
        }
        publish(t);
    }
    t->ok = ZR_TRUE;
}
static TZrBool run(ZrLibCallContext *c, SZrTypeValue *v, Operation op) {
    TextCall t = {.call = c, .result = v, .op = op};
    EZrThreadStatus status = ZrCore_Exception_TryRun(c->state, apply, &t);
    ZrLib_TempValueRoot_End(&t.elementRoot);
    ZrLib_TempValueRoot_End(&t.arrayRoot);
    ZrCore_StringBuilder_Dispose(&t.output);
    ZrCore_StringBuilder_Dispose(&t.delimiter);
    ZrCore_StringBuilder_Dispose(&t.source);
    if (status != ZR_THREAD_STATUS_FINE)
        ZrCore_Exception_Throw(c->state, status);
    return t.ok;
}
#define TEXT_OP(name, op)                                                                                              \
    static TZrBool name(ZrLibCallContext *c, SZrTypeValue *v) { return run(c, v, op); }
TEXT_OP(slice, SLICE)
TEXT_OP(index_of, SEARCH) TEXT_OP(starts, PREFIX) TEXT_OP(ends, SUFFIX) TEXT_OP(trim, TRIM) TEXT_OP(lower, LOWER)
        TEXT_OP(upper, UPPER) TEXT_OP(split, SPLIT) TEXT_OP(join, JOIN) TEXT_OP(format, FORMAT)
                TEXT_OP(finish, FINISH) static TZrBool builder_init(ZrLibCallContext *c, SZrTypeValue *result) {
    SZrObject *array = ZrLib_Array_New(c->state);
    if (!array)
        oom(c->state);
    SZrTypeValue chunks;
    ZrLib_Value_SetObject(c->state, &chunks, array, ZR_VALUE_TYPE_ARRAY);
    SZrTypeValue *self = ZrLib_CallContext_Self(c);
    if (!self || !self->value.object)
        return ZR_FALSE;
    ZrLib_Object_SetFieldCString(c->state, (SZrObject *) self->value.object, "chunks", &chunks);
    ZrLib_Value_SetNull(result);
    return ZR_TRUE;
}
static TZrBool builder_append(ZrLibCallContext *c, SZrTypeValue *result) {
    SZrString *s;
    if (!ZrLib_CallContext_ReadString(c, 0, &s))
        return ZR_FALSE;
    TextCall t = {.call = c, .op = FINISH};
    SZrObject *array = parts(&t);
    if (!array)
        return ZR_FALSE;
    if (!ZrLib_Array_PushValue(c->state, array, ZrLib_CallContext_Argument(c, 0)))
        oom(c->state);
    ZrLib_Value_SetNull(result);
    return ZR_TRUE;
}

/* No whitespace, locale-dependent separators, hex forms, NaN or infinity. */
static TZrBool decimal_syntax(const char *s, size_t n, TZrBool floating) {
    size_t p = 0, digits = 0;
    if (p < n && (s[p] == '+' || s[p] == '-'))
        ++p;
    while (p < n && s[p] >= '0' && s[p] <= '9') {
        ++p;
        ++digits;
    }
    if (floating && p < n && s[p] == '.') {
        ++p;
        while (p < n && s[p] >= '0' && s[p] <= '9') {
            ++p;
            ++digits;
        }
    }
    if (!digits)
        return ZR_FALSE;
    if (floating && p < n && (s[p] == 'e' || s[p] == 'E')) {
        ++p;
        if (p < n && (s[p] == '+' || s[p] == '-'))
            ++p;
        size_t first = p;
        while (p < n && s[p] >= '0' && s[p] <= '9')
            ++p;
        if (p == first)
            return ZR_FALSE;
    }
    return p == n;
}
static TZrBool parse_value(ZrLibCallContext *c, EZrValueType kind, SZrTypeValue *v) {
    SZrString *s;
    if (!ZrLib_CallContext_ReadString(c, 0, &s))
        return ZR_FALSE;
    char *p = ZrCore_String_GetNativeString(s);
    size_t n = ZrCore_String_GetByteLength(s);
    char *end = NULL;
    if (kind == ZR_VALUE_TYPE_NULL) {
        if (n != 4 || memcmp(p, "null", 4))
            return ZR_FALSE;
        ZrLib_Value_SetNull(v);
        return ZR_TRUE;
    }
    if (kind == ZR_VALUE_TYPE_STRING) {
        ZrLib_Value_SetStringObject(c->state, v, s);
        return ZR_TRUE;
    }
    if (kind == ZR_VALUE_TYPE_BOOL) {
        if (n == 4 && !memcmp(p, "true", 4))
            ZrLib_Value_SetBool(c->state, v, ZR_TRUE);
        else if (n == 5 && !memcmp(p, "false", 5))
            ZrLib_Value_SetBool(c->state, v, ZR_FALSE);
        else
            return ZR_FALSE;
        return ZR_TRUE;
    }
    if (!decimal_syntax(p, n, ZR_VALUE_IS_TYPE_FLOAT(kind)))
        return ZR_FALSE;
    errno = 0;
    if (ZR_VALUE_IS_TYPE_SIGNED_INT(kind)) {
        intmax_t number = strtoimax(p, &end, 10);
        if (errno == ERANGE || end != p + n)
            return ZR_FALSE;
        if ((kind == ZR_VALUE_TYPE_INT8 && (number < INT8_MIN || number > INT8_MAX)) ||
            (kind == ZR_VALUE_TYPE_INT16 && (number < INT16_MIN || number > INT16_MAX)) ||
            (kind == ZR_VALUE_TYPE_INT32 && (number < INT32_MIN || number > INT32_MAX)))
            return ZR_FALSE;
        ZrCore_Value_InitAsInt(c->state, v, (TZrInt64) number);
    } else if (ZR_VALUE_IS_TYPE_UNSIGNED_INT(kind)) {
        if (*p == '-')
            return ZR_FALSE;
        uintmax_t number = strtoumax(p, &end, 10);
        if (errno == ERANGE || end != p + n)
            return ZR_FALSE;
        if ((kind == ZR_VALUE_TYPE_UINT8 && number > UINT8_MAX) ||
            (kind == ZR_VALUE_TYPE_UINT16 && number > UINT16_MAX) ||
            (kind == ZR_VALUE_TYPE_UINT32 && number > UINT32_MAX))
            return ZR_FALSE;
        ZrCore_Value_InitAsUInt(c->state, v, (TZrUInt64) number);
    } else {
#ifdef _WIN32
        _locale_t loc = _create_locale(LC_NUMERIC, "C");
        if (!loc)
            oom(c->state);
        errno = 0;
        double number = _strtod_l(p, &end, loc);
        int err = errno;
        _free_locale(loc);
#else
        locale_t loc = newlocale(LC_NUMERIC_MASK, "C", (locale_t) 0);
        if (!loc)
            oom(c->state);
        errno = 0;
        double number = strtod_l(p, &end, loc);
        int err = errno;
        freelocale(loc);
#endif
        if (err == ERANGE || !isfinite(number) || end != p + n)
            return ZR_FALSE;
        if (kind == ZR_VALUE_TYPE_FLOAT) {
            if (fabs(number) > FLT_MAX || (number != 0.0 && (float) number == 0.0f))
                return ZR_FALSE;
            number = (float) number;
        }
        ZrCore_Value_InitAsFloat(c->state, v, number);
    }
    v->type = kind;
    return ZR_TRUE;
}
static TZrBool parse_result(ZrLibCallContext *c, SZrTypeValue *result, EZrValueType kind, TZrBool tryParse) {
    SZrTypeValue value;
    ZrCore_Value_ResetAsNull(&value);
    TZrBool valid = parse_value(c, kind, &value);
    if (tryParse) {
        if (valid && !ZrLib_CallContext_WriteBackArgument(c, 1, &value))
            return ZR_FALSE;
        ZrLib_Value_SetBool(c->state, result, valid);
        return ZR_TRUE;
    }
    if (!valid)
        ZrLib_CallContext_RaiseTypeError(c, 0, "text within the declared primitive range");
    *result = value;
    return ZR_TRUE;
}
static TZrBool parseBool(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_BOOL, 0); }
static TZrBool tryParseBool(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_BOOL, 1); }
static TZrBool parseI8(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_INT8, 0); }
static TZrBool tryParseI8(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_INT8, 1); }
static TZrBool parseI16(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_INT16, 0); }
static TZrBool tryParseI16(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_INT16, 1); }
static TZrBool parseI32(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_INT32, 0); }
static TZrBool tryParseI32(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_INT32, 1); }
static TZrBool parseInt(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_INT64, 0); }
static TZrBool tryParseInt(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_INT64, 1); }
static TZrBool parseU8(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_UINT8, 0); }
static TZrBool tryParseU8(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_UINT8, 1); }
static TZrBool parseU16(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_UINT16, 0); }
static TZrBool tryParseU16(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_UINT16, 1); }
static TZrBool parseU32(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_UINT32, 0); }
static TZrBool tryParseU32(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_UINT32, 1); }
static TZrBool parseUInt(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_UINT64, 0); }
static TZrBool tryParseUInt(ZrLibCallContext *c, SZrTypeValue *v) {
    return parse_result(c, v, ZR_VALUE_TYPE_UINT64, 1);
}
static TZrBool parseF32(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_FLOAT, 0); }
static TZrBool tryParseF32(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_FLOAT, 1); }
static TZrBool parseFloat(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_DOUBLE, 0); }
static TZrBool tryParseFloat(ZrLibCallContext *c, SZrTypeValue *v) {
    return parse_result(c, v, ZR_VALUE_TYPE_DOUBLE, 1);
}
static TZrBool parseString(ZrLibCallContext *c, SZrTypeValue *v) { return parse_result(c, v, ZR_VALUE_TYPE_STRING, 0); }
static TZrBool tryParseString(ZrLibCallContext *c, SZrTypeValue *v) {
    return parse_result(c, v, ZR_VALUE_TYPE_STRING, 1);
}

static TZrBool parseNull(ZrLibCallContext *c, SZrTypeValue *v) {
    return parse_result(c, v, ZR_VALUE_TYPE_NULL, ZR_FALSE);
}
static TZrBool tryParseNull(ZrLibCallContext *c, SZrTypeValue *v) {
    return parse_result(c, v, ZR_VALUE_TYPE_NULL, ZR_TRUE);
}
const ZrLibModuleDescriptor *ZrSystem_Text_GetModule(void) {
    static const ZrLibParameterDescriptor p_slice[] = {
            {"text", "string", NULL, 0}, {"start", "int", NULL, 0}, {"end", "int", NULL, 0}};
    static const ZrLibParameterDescriptor p_indexOf[] = {{"text", "string", NULL, 0}, {"search", "string", NULL, 0}};
    static const ZrLibParameterDescriptor p_startsWith[] = {{"text", "string", NULL, 0}, {"prefix", "string", NULL, 0}};
    static const ZrLibParameterDescriptor p_endsWith[] = {{"text", "string", NULL, 0}, {"suffix", "string", NULL, 0}};
    static const ZrLibParameterDescriptor p_trim[] = {{"text", "string", NULL, 0}};
    static const ZrLibParameterDescriptor p_toUpper[] = {{"text", "string", NULL, 0}};
    static const ZrLibParameterDescriptor p_toLower[] = {{"text", "string", NULL, 0}};
    static const ZrLibParameterDescriptor p_split[] = {{"text", "string", NULL, 0}, {"delimiter", "string", NULL, 0}};
    static const ZrLibParameterDescriptor p_join[] = {{"separator", "string", NULL, 0}, {"parts", "string[]", NULL, 0}};
    static const ZrLibParameterDescriptor p_format[] = {{"pattern", "string", NULL, 0}, {"parts", "string[]", NULL, 0}};
    static const ZrLibParameterDescriptor p_parseBool[] = {{"text", "string", NULL, 0}};
    static const ZrLibParameterDescriptor p_tryParseBool[] = {{"text", "string", NULL, 0},
                                                              {"out", "bool", NULL, ZR_LIB_PARAMETER_PASSING_MODE_OUT}};
    static const ZrLibParameterDescriptor p_parseI8[] = {{"text", "string", NULL, 0}};
    static const ZrLibParameterDescriptor p_tryParseI8[] = {{"text", "string", NULL, 0},
                                                            {"out", "i8", NULL, ZR_LIB_PARAMETER_PASSING_MODE_OUT}};
    static const ZrLibParameterDescriptor p_parseI16[] = {{"text", "string", NULL, 0}};
    static const ZrLibParameterDescriptor p_tryParseI16[] = {{"text", "string", NULL, 0},
                                                             {"out", "i16", NULL, ZR_LIB_PARAMETER_PASSING_MODE_OUT}};
    static const ZrLibParameterDescriptor p_parseI32[] = {{"text", "string", NULL, 0}};
    static const ZrLibParameterDescriptor p_tryParseI32[] = {{"text", "string", NULL, 0},
                                                             {"out", "i32", NULL, ZR_LIB_PARAMETER_PASSING_MODE_OUT}};
    static const ZrLibParameterDescriptor p_parseInt[] = {{"text", "string", NULL, 0}};
    static const ZrLibParameterDescriptor p_tryParseInt[] = {{"text", "string", NULL, 0},
                                                             {"out", "int", NULL, ZR_LIB_PARAMETER_PASSING_MODE_OUT}};
    static const ZrLibParameterDescriptor p_parseU8[] = {{"text", "string", NULL, 0}};
    static const ZrLibParameterDescriptor p_tryParseU8[] = {{"text", "string", NULL, 0},
                                                            {"out", "u8", NULL, ZR_LIB_PARAMETER_PASSING_MODE_OUT}};
    static const ZrLibParameterDescriptor p_parseU16[] = {{"text", "string", NULL, 0}};
    static const ZrLibParameterDescriptor p_tryParseU16[] = {{"text", "string", NULL, 0},
                                                             {"out", "u16", NULL, ZR_LIB_PARAMETER_PASSING_MODE_OUT}};
    static const ZrLibParameterDescriptor p_parseU32[] = {{"text", "string", NULL, 0}};
    static const ZrLibParameterDescriptor p_tryParseU32[] = {{"text", "string", NULL, 0},
                                                             {"out", "u32", NULL, ZR_LIB_PARAMETER_PASSING_MODE_OUT}};
    static const ZrLibParameterDescriptor p_parseUInt[] = {{"text", "string", NULL, 0}};
    static const ZrLibParameterDescriptor p_tryParseUInt[] = {{"text", "string", NULL, 0},
                                                              {"out", "uint", NULL, ZR_LIB_PARAMETER_PASSING_MODE_OUT}};
    static const ZrLibParameterDescriptor p_parseF32[] = {{"text", "string", NULL, 0}};
    static const ZrLibParameterDescriptor p_tryParseF32[] = {{"text", "string", NULL, 0},
                                                             {"out", "f32", NULL, ZR_LIB_PARAMETER_PASSING_MODE_OUT}};
    static const ZrLibParameterDescriptor p_parseFloat[] = {{"text", "string", NULL, 0}};
    static const ZrLibParameterDescriptor p_tryParseFloat[] = {
            {"text", "string", NULL, 0}, {"out", "float", NULL, ZR_LIB_PARAMETER_PASSING_MODE_OUT}};
    static const ZrLibParameterDescriptor p_parseString[] = {{"text", "string", NULL, 0}};
    static const ZrLibParameterDescriptor p_tryParseString[] = {
            {"text", "string", NULL, 0}, {"out", "string", NULL, ZR_LIB_PARAMETER_PASSING_MODE_OUT}};
    static const ZrLibParameterDescriptor p_tryParseNull[] = {{"text", "string", NULL, 0},
                                                              {"out", "null", NULL, ZR_LIB_PARAMETER_PASSING_MODE_OUT}};
    static const ZrLibFunctionDescriptor functions[] = {
            {"parseNull", 1, 1, parseNull, "null", "Parse the literal null.", p_trim, 1},
            {"tryParseNull", 2, 2, tryParseNull, "bool", "Recognize the literal null.", p_tryParseNull, 2},
            {"slice", 3, 3, slice, "string", "Slice by half-open code point offsets.", p_slice, 3},
            {"indexOf", 2, 2, index_of, "int", "Find the first code point offset or -1.", p_indexOf, 2},
            {"startsWith", 2, 2, starts, "bool", "Test a prefix.", p_startsWith, 2},
            {"endsWith", 2, 2, ends, "bool", "Test a suffix.", p_endsWith, 2},
            {"trim", 1, 1, trim, "string", "Remove surrounding Unicode whitespace.", p_trim, 1},
            {"toUpper", 1, 1, upper, "string", "Unicode simple uppercase mapping.", p_toUpper, 1},
            {"toLower", 1, 1, lower, "string", "Unicode simple lowercase mapping.", p_toLower, 1},
            {"split", 2, 2, split, "string[]", "Split on a nonempty literal, retaining empty fields.", p_split, 2},
            {"join", 2, 2, join, "string", "Join strings without coercion.", p_join, 2},
            {"format", 2, 2, format, "string", "Replace indexed string fields and escaped braces.", p_format, 2},
            {"parseBool", 1, 1, parseBool, "bool", "Parse bool or raise a type error.", p_parseBool, 1},
            {"tryParseBool", 2, 2, tryParseBool, "bool", "Parse bool; write the out parameter on success.",
             p_tryParseBool, 2},
            {"parseI8", 1, 1, parseI8, "i8", "Parse i8 or raise a type error.", p_parseI8, 1},
            {"tryParseI8", 2, 2, tryParseI8, "bool", "Parse i8; write the out parameter on success.", p_tryParseI8, 2},
            {"parseI16", 1, 1, parseI16, "i16", "Parse i16 or raise a type error.", p_parseI16, 1},
            {"tryParseI16", 2, 2, tryParseI16, "bool", "Parse i16; write the out parameter on success.", p_tryParseI16,
             2},
            {"parseI32", 1, 1, parseI32, "i32", "Parse i32 or raise a type error.", p_parseI32, 1},
            {"tryParseI32", 2, 2, tryParseI32, "bool", "Parse i32; write the out parameter on success.", p_tryParseI32,
             2},
            {"parseInt", 1, 1, parseInt, "int", "Parse int or raise a type error.", p_parseInt, 1},
            {"tryParseInt", 2, 2, tryParseInt, "bool", "Parse int; write the out parameter on success.", p_tryParseInt,
             2},
            {"parseU8", 1, 1, parseU8, "u8", "Parse u8 or raise a type error.", p_parseU8, 1},
            {"tryParseU8", 2, 2, tryParseU8, "bool", "Parse u8; write the out parameter on success.", p_tryParseU8, 2},
            {"parseU16", 1, 1, parseU16, "u16", "Parse u16 or raise a type error.", p_parseU16, 1},
            {"tryParseU16", 2, 2, tryParseU16, "bool", "Parse u16; write the out parameter on success.", p_tryParseU16,
             2},
            {"parseU32", 1, 1, parseU32, "u32", "Parse u32 or raise a type error.", p_parseU32, 1},
            {"tryParseU32", 2, 2, tryParseU32, "bool", "Parse u32; write the out parameter on success.", p_tryParseU32,
             2},
            {"parseUInt", 1, 1, parseUInt, "uint", "Parse uint or raise a type error.", p_parseUInt, 1},
            {"tryParseUInt", 2, 2, tryParseUInt, "bool", "Parse uint; write the out parameter on success.",
             p_tryParseUInt, 2},
            {"parseF32", 1, 1, parseF32, "f32", "Parse f32 or raise a type error.", p_parseF32, 1},
            {"tryParseF32", 2, 2, tryParseF32, "bool", "Parse float; write the out parameter on success.",
             p_tryParseF32, 2},
            {"parseFloat", 1, 1, parseFloat, "float", "Parse float or raise a type error.", p_parseFloat, 1},
            {"tryParseFloat", 2, 2, tryParseFloat, "bool", "Parse float; write the out parameter on success.",
             p_tryParseFloat, 2},
            {"parseString", 1, 1, parseString, "string", "Parse string or raise a type error.", p_parseString, 1},
            {"tryParseString", 2, 2, tryParseString, "bool", "Parse string; write the out parameter on success.",
             p_tryParseString, 2}};
    static const ZrLibMethodDescriptor methods[] = {
            ZR_LIB_METHOD_DESCRIPTOR_INIT("append", 1, 1, builder_append, "null", "Append a string fragment.", ZR_FALSE,
                                          p_trim, 1),
            ZR_LIB_METHOD_DESCRIPTOR_INIT("toString", 0, 0, finish, "string", "Join all fragments.", ZR_FALSE, NULL,
                                          0)};
    static const ZrLibMetaMethodDescriptor ctor[] = {
            {ZR_META_CONSTRUCTOR, 0, 0, builder_init, "StringBuilder", "Create an empty builder.", NULL, 0}};
    static const ZrLibTypeDescriptor types[] = {
            ZR_LIB_TYPE_DESCRIPTOR_INIT("StringBuilder", ZR_OBJECT_PROTOTYPE_TYPE_CLASS, NULL, 0, methods, 2, ctor, 1,
                                        "Accumulates managed string fragments until toString().", NULL, NULL, 0, NULL,
                                        0, NULL, ZR_TRUE, ZR_TRUE, "StringBuilder()", NULL, 0)};
    static const ZrLibModuleDescriptor module = {.abiVersion = ZR_VM_NATIVE_PLUGIN_ABI_VERSION,
                                                 .moduleName = "zr.text",
                                                 .functions = functions,
                                                 .functionCount = sizeof(functions) / sizeof(functions[0]),
                                                 .types = types,
                                                 .typeCount = 1,
                                                 .moduleVersion = "1.0.0",
                                                 .minRuntimeAbi = ZR_VM_NATIVE_RUNTIME_ABI_VERSION,
                                                 .documentation = "Unicode strings and invariant primitive parsing."};
    return &module;
}
