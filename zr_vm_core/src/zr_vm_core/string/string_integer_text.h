#ifndef ZR_VM_CORE_STRING_INTEGER_TEXT_H
#define ZR_VM_CORE_STRING_INTEGER_TEXT_H

#include "zr_vm_core/string.h"

/* A sign, 20 digits and the terminator. */
#define STRING_INTEGER_TEXT_SIZE 22u

/* Writes a decimal number and a terminator, as printf does for %llu, and returns the length without it. */
static ZR_FORCE_INLINE TZrSize string_write_unsigned_integer(TZrChar *buffer, TZrUInt64 value) {
    TZrChar digits[STRING_INTEGER_TEXT_SIZE];
    TZrSize length = 0u;

    do {
        digits[length++] = (TZrChar)('0' + (TZrChar)(value % 10u));
        value /= 10u;
    } while (value != 0u);
    for (TZrSize index = 0u; index < length; index++) {
        buffer[index] = digits[length - 1u - index];
    }
    buffer[length] = '\0';
    return length;
}

/* The same for %lld. */
static ZR_FORCE_INLINE TZrSize string_write_signed_integer(TZrChar *buffer, TZrInt64 value) {
    if (value >= 0) return string_write_unsigned_integer(buffer, (TZrUInt64)value);
    /* The smallest integer has no positive counterpart, so negate without a sign. */
    buffer[0] = '-';
    return 1u + string_write_unsigned_integer(buffer + 1, (TZrUInt64)0u - (TZrUInt64)value);
}

#endif
