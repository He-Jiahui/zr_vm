/* Parser for the LLVM assembly subset written by the whole-program AOT lowering.
 *
 * The lowering has a single textual output.  LLVM consumes it directly for
 * cross-platform builds; this file turns the same text into platform IR so that
 * the in-tree encoders need no LLVM.  Constructs outside the subset fail with
 * the line they appear on. */
#include "machine_internal.h"

#include <stdio.h>
#include <stdlib.h>

#define NAME_MAX_LENGTH 256u
#define NONE ZR_MIR_ID_NONE

typedef enum EZrTextKind { TEXT_SCALAR = 0, TEXT_ARRAY, TEXT_STRUCT } EZrTextKind;

typedef struct SZrTextType {
    EZrTextKind kind;
    EZrMirType scalar;
    TZrUInt64 size;
    TZrUInt32 align;
    TZrUInt32 element;          /* array element type */
    TZrUInt64 count;            /* array length or field count */
    TZrUInt32 firstField;
} SZrTextType;

typedef struct SZrTextField {
    TZrUInt32 type;
    TZrUInt64 offset;
} SZrTextField;

typedef struct SZrTextName {
    const TZrChar *text;
    TZrUInt32 length;
    TZrUInt32 value;
} SZrTextName;

/* Open addressing map from a slice of the input to an index. */
typedef struct SZrTextMap {
    SZrTextName *entries;
    TZrUInt32 capacity;
    TZrUInt32 count;
} SZrTextMap;

/* An address with a register base keeps its offset so that accesses can fold it. */
typedef struct SZrTextValue {
    SZrMirOperand operand;
    TZrInt64 offset;
    TZrUInt32 type;
    TZrBool defined;
    TZrBool consumed;           /* aggregate copied straight to its destination */
} SZrTextValue;

typedef struct SZrTextParser {
    const TZrChar *begin;
    const TZrChar *at;
    const TZrChar *end;
    SZrMirModule *module;
    SZrMirFunction *function;
    SZrTextType *types;
    TZrUInt32 typeCount;
    TZrUInt32 typeCapacity;
    SZrTextField *fields;
    TZrUInt32 fieldCount;
    TZrUInt32 fieldCapacity;
    SZrTextMap typeNames;
    SZrTextMap localNames;
    SZrTextMap labelNames;
    SZrTextValue *locals;
    TZrUInt32 localCount;
    TZrUInt32 localCapacity;
    TZrUInt32 pendingAggregate; /* local whose load has not been materialized */
    TZrBool blockOpen;
    EZrMachineStatus status;
    const TZrChar *failedAt;
    TZrChar message[128];
} SZrTextParser;

/* Scalar type indices equal their EZrMirType value. */
#define SCALAR_TYPES ((TZrUInt32)ZR_MIR_TYPE_F64 + 1u)

static TZrBool fail_with(SZrTextParser *p, EZrMachineStatus status, const TZrChar *message) {
    if (p->status == ZR_MACHINE_OK) {
        p->status = status;
        p->failedAt = p->at;
        snprintf(p->message, sizeof(p->message), "%s", message);
    }
    return ZR_FALSE;
}

static TZrBool fail(SZrTextParser *p, const TZrChar *message) {
    return fail_with(p, ZR_MACHINE_SYNTAX, message);
}

static TZrBool out_of_memory(SZrTextParser *p) {
    return fail_with(p, ZR_MACHINE_OUT_OF_MEMORY, "text parser ran out of memory");
}

/* --- Names --- */

static TZrUInt32 name_hash(const TZrChar *text, TZrUInt32 length) {
    TZrUInt32 hash = 2166136261u;
    for (TZrUInt32 i = 0u; i < length; ++i) hash = (hash ^ (TZrByte)text[i]) * 16777619u;
    return hash;
}

static SZrTextName *map_slot(const SZrTextMap *map, const TZrChar *text, TZrUInt32 length) {
    TZrUInt32 slot = name_hash(text, length) & (map->capacity - 1u);
    while (map->entries[slot].text != ZR_NULL &&
           (map->entries[slot].length != length || memcmp(map->entries[slot].text, text, length) != 0)) {
        slot = (slot + 1u) & (map->capacity - 1u);
    }
    return &map->entries[slot];
}

/* Returns the entry; a new one has value NONE. */
static SZrTextName *map_find(SZrTextParser *p, SZrTextMap *map, const TZrChar *text, TZrUInt32 length) {
    SZrTextName *entry;
    if ((map->count + 1u) * 2u > map->capacity) {
        SZrTextMap grown;
        grown.capacity = map->capacity == 0u ? 64u : map->capacity * 2u;
        grown.count = map->count;
        grown.entries = (SZrTextName *)calloc(grown.capacity, sizeof(*grown.entries));
        if (grown.entries == ZR_NULL) {
            out_of_memory(p);
            return ZR_NULL;
        }
        for (TZrUInt32 i = 0u; i < map->capacity; ++i) {
            if (map->entries[i].text != ZR_NULL) {
                *map_slot(&grown, map->entries[i].text, map->entries[i].length) = map->entries[i];
            }
        }
        free(map->entries);
        *map = grown;
    }
    entry = map_slot(map, text, length);
    if (entry->text == ZR_NULL) {
        entry->text = text;
        entry->length = length;
        entry->value = NONE;
        map->count++;
    }
    return entry;
}

static void map_clear(SZrTextMap *map) {
    if (map->entries != ZR_NULL) memset(map->entries, 0, (TZrSize)map->capacity * sizeof(*map->entries));
    map->count = 0u;
}

/* --- Lexing --- */

static void skip_space(SZrTextParser *p) {
    while (p->at < p->end) {
        if (*p->at == ';') {
            while (p->at < p->end && *p->at != '\n') ++p->at;
        } else if (*p->at == ' ' || *p->at == '\t' || *p->at == '\n' || *p->at == '\r') {
            ++p->at;
        } else {
            return;
        }
    }
}

static TZrBool is_name_char(TZrChar c) {
    return (TZrBool)((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                     c == '.' || c == '$' || c == '-');
}

static TZrUInt32 peek_word(SZrTextParser *p) {
    TZrUInt32 length = 0u;
    skip_space(p);
    while (p->at + length < p->end && is_name_char(p->at[length])) ++length;
    return length;
}

static TZrBool accept_char(SZrTextParser *p, TZrChar c) {
    skip_space(p);
    if (p->at >= p->end || *p->at != c) return ZR_FALSE;
    ++p->at;
    return ZR_TRUE;
}

static TZrBool expect_char(SZrTextParser *p, TZrChar c) {
    TZrChar message[] = "expected ' '";
    if (accept_char(p, c)) return ZR_TRUE;
    message[10] = c;
    return fail(p, message);
}

static TZrBool accept_word(SZrTextParser *p, const TZrChar *word) {
    TZrUInt32 length = peek_word(p);
    if (length != strlen(word) || memcmp(p->at, word, length) != 0) return ZR_FALSE;
    p->at += length;
    return ZR_TRUE;
}

static TZrBool expect_word(SZrTextParser *p, const TZrChar *word) {
    TZrChar message[64];
    if (accept_word(p, word)) return ZR_TRUE;
    snprintf(message, sizeof(message), "expected '%s'", word);
    return fail(p, message);
}

/* Name after a sigil, as a slice of the input. */
static TZrBool sigil_name(SZrTextParser *p, TZrChar sigil, const TZrChar **text, TZrUInt32 *length) {
    if (!accept_char(p, sigil)) return fail(p, sigil == '%' ? "expected a local name" : "expected a global name");
    *text = p->at;
    *length = 0u;
    while (p->at < p->end && is_name_char(*p->at)) {
        ++p->at;
        ++*length;
    }
    if (*length == 0u || *length >= NAME_MAX_LENGTH) return fail(p, "name is empty, quoted or too long");
    return ZR_TRUE;
}

static TZrUInt32 global_symbol(SZrTextParser *p) {
    TZrChar name[NAME_MAX_LENGTH];
    const TZrChar *text;
    TZrUInt32 length;
    TZrUInt32 symbol;
    if (!sigil_name(p, '@', &text, &length)) return NONE;
    memcpy(name, text, length);
    name[length] = '\0';
    symbol = ZrCore_MachineIr_Symbol(p->module, name);
    if (symbol == NONE) out_of_memory(p);
    return symbol;
}

static TZrBool parse_integer(SZrTextParser *p, TZrUInt64 *bits) {
    TZrBool negative;
    TZrUInt64 value = 0u;
    const TZrChar *start;
    skip_space(p);
    negative = (TZrBool)(p->at < p->end && *p->at == '-');
    if (negative) ++p->at;
    start = p->at;
    while (p->at < p->end && *p->at >= '0' && *p->at <= '9') {
        TZrUInt64 digit = (TZrUInt64)(*p->at - '0');
        if (value > (UINT64_MAX - digit) / 10u) return fail(p, "integer is too large");
        value = value * 10u + digit;
        ++p->at;
    }
    if (p->at == start || (p->at < p->end && is_name_char(*p->at))) return fail(p, "expected an integer");
    *bits = negative ? (TZrUInt64)0 - value : value;
    return ZR_TRUE;
}

/* --- Types --- */

static TZrUInt32 add_type(SZrTextParser *p, const SZrTextType *type) {
    if (!zr_machine_reserve((void **)&p->types, &p->typeCapacity, p->typeCount + 1u, sizeof(*p->types))) {
        out_of_memory(p);
        return NONE;
    }
    p->types[p->typeCount] = *type;
    return p->typeCount++;
}

static TZrBool init_types(SZrTextParser *p) {
    for (TZrUInt32 i = 0u; i < SCALAR_TYPES; ++i) {
        SZrTextType type;
        memset(&type, 0, sizeof(type));
        type.kind = TEXT_SCALAR;
        type.scalar = (EZrMirType)i;
        type.size = zr_mir_type_size(type.scalar);
        type.align = type.size == 0u ? 1u : (TZrUInt32)type.size;
        if (add_type(p, &type) == NONE) return ZR_FALSE;
    }
    return ZR_TRUE;
}

static TZrUInt32 parse_type(SZrTextParser *p, TZrUInt32 depth);

static TZrUInt32 parse_struct_body(SZrTextParser *p, TZrUInt32 depth) {
    TZrUInt32 members[256];
    TZrUInt32 count = 0u;
    SZrTextType type;

    memset(&type, 0, sizeof(type));
    type.kind = TEXT_STRUCT;
    type.align = 1u;
    if (!accept_char(p, '}')) {
        do {
            if (count == 256u) {
                fail_with(p, ZR_MACHINE_UNSUPPORTED, "structure has too many fields");
                return NONE;
            }
            members[count] = parse_type(p, depth + 1u);
            if (members[count] == NONE) return NONE;
            ++count;
        } while (accept_char(p, ','));
        if (!expect_char(p, '}')) return NONE;
    }
    if (!zr_machine_reserve((void **)&p->fields, &p->fieldCapacity, p->fieldCount + count + 1u, sizeof(*p->fields))) {
        out_of_memory(p);
        return NONE;
    }
    type.firstField = p->fieldCount;
    type.count = count;
    for (TZrUInt32 i = 0u; i < count; ++i) {
        const SZrTextType *member = &p->types[members[i]];
        type.size = (type.size + member->align - 1u) & ~(TZrUInt64)(member->align - 1u);
        p->fields[p->fieldCount].type = members[i];
        p->fields[p->fieldCount++].offset = type.size;
        type.size += member->size;
        if (member->align > type.align) type.align = member->align;
    }
    type.size = (type.size + type.align - 1u) & ~(TZrUInt64)(type.align - 1u);
    return add_type(p, &type);
}

static TZrUInt32 parse_type(SZrTextParser *p, TZrUInt32 depth) {
    static const struct {
        const TZrChar *name;
        EZrMirType type;
    } SCALARS[] = {{"ptr", ZR_MIR_TYPE_PTR}, {"i64", ZR_MIR_TYPE_I64}, {"i32", ZR_MIR_TYPE_I32},
                   {"i8", ZR_MIR_TYPE_I8},   {"i1", ZR_MIR_TYPE_I1},   {"i16", ZR_MIR_TYPE_I16},
                   {"double", ZR_MIR_TYPE_F64}, {"void", ZR_MIR_TYPE_VOID}};

    if (depth > 32u) {
        fail_with(p, ZR_MACHINE_UNSUPPORTED, "type is nested too deeply");
        return NONE;
    }
    skip_space(p);
    if (p->at < p->end && *p->at == '%') {
        const TZrChar *text;
        TZrUInt32 length;
        SZrTextName *entry;
        if (!sigil_name(p, '%', &text, &length)) return NONE;
        entry = map_find(p, &p->typeNames, text, length);
        if (entry == ZR_NULL) return NONE;
        if (entry->value == NONE) fail(p, "type is not defined");
        return entry->value;
    }
    if (accept_char(p, '[')) {
        SZrTextType type;
        memset(&type, 0, sizeof(type));
        type.kind = TEXT_ARRAY;
        if (!parse_integer(p, &type.count) || !expect_word(p, "x")) return NONE;
        type.element = parse_type(p, depth + 1u);
        if (type.element == NONE || !expect_char(p, ']')) return NONE;
        type.align = p->types[type.element].align;
        if (p->types[type.element].size != 0u && type.count > INT32_MAX / p->types[type.element].size) {
            fail_with(p, ZR_MACHINE_RANGE, "array is too large");
            return NONE;
        }
        type.size = type.count * p->types[type.element].size;
        return add_type(p, &type);
    }
    if (accept_char(p, '{')) return parse_struct_body(p, depth);
    for (TZrUInt32 i = 0u; i < sizeof(SCALARS) / sizeof(SCALARS[0]); ++i) {
        if (accept_word(p, SCALARS[i].name)) return (TZrUInt32)SCALARS[i].type;
    }
    fail(p, "expected a supported type");
    return NONE;
}

static EZrMirType scalar_of(const SZrTextParser *p, TZrUInt32 type) {
    return p->types[type].kind == TEXT_SCALAR ? p->types[type].scalar : ZR_MIR_TYPE_VOID;
}

static EZrMirType parse_scalar(SZrTextParser *p) {
    TZrUInt32 type = parse_type(p, 0u);
    if (type == NONE) return ZR_MIR_TYPE_VOID;
    if (scalar_of(p, type) == ZR_MIR_TYPE_VOID) fail(p, "expected a scalar type");
    return scalar_of(p, type);
}

/* --- Constants --- */

static TZrBool parse_float_bits(SZrTextParser *p, TZrUInt64 *bits) {
    TZrChar buffer[64];
    TZrUInt32 length = 0u;
    TZrChar *stop;
    double value;

    skip_space(p);
    while (p->at < p->end && length + 1u < sizeof(buffer) && (is_name_char(*p->at) || *p->at == '+')) {
        buffer[length++] = *p->at++;
    }
    buffer[length] = '\0';
    if (length > 2u && buffer[0] == '0' && buffer[1] == 'x') {
        /* LLVM writes the bit pattern of a double in hexadecimal. */
        *bits = strtoull(buffer + 2, &stop, 16);
        if (*stop != '\0' || length > 18u) return fail(p, "expected a double bit pattern");
        return ZR_TRUE;
    }
    value = strtod(buffer, &stop);
    if (length == 0u || *stop != '\0') return fail(p, "expected a double");
    memcpy(bits, &value, sizeof(value));
    return ZR_TRUE;
}

static TZrBool parse_scalar_constant(SZrTextParser *p, EZrMirType type, TZrUInt64 *bits) {
    if (accept_word(p, "zeroinitializer")) {
        *bits = 0u;
        return ZR_TRUE;
    }
    switch (type) {
        case ZR_MIR_TYPE_PTR:
            *bits = 0u;
            return expect_word(p, "null");
        case ZR_MIR_TYPE_F64: return parse_float_bits(p, bits);
        case ZR_MIR_TYPE_I1:
            if (accept_word(p, "true")) {
                *bits = 1u;
                return ZR_TRUE;
            }
            if (accept_word(p, "false")) {
                *bits = 0u;
                return ZR_TRUE;
            }
            return parse_integer(p, bits);
        default: return parse_integer(p, bits);
    }
}

typedef struct SZrTextInitializer {
    TZrByte *bytes;
    SZrMirDataRelocation *relocations;
    TZrUInt32 relocationCount;
    TZrUInt32 relocationCapacity;
} SZrTextInitializer;

static TZrInt32 hex_digit(TZrChar c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static TZrBool parse_string(SZrTextParser *p, const SZrTextType *type, TZrByte *bytes) {
    TZrUInt64 length = 0u;
    if (type->kind != TEXT_ARRAY || scalar_of(p, type->element) != ZR_MIR_TYPE_I8) {
        return fail(p, "string needs an i8 array type");
    }
    while (p->at < p->end && *p->at != '"') {
        TZrByte value = (TZrByte)*p->at++;
        if (value == '\\') {
            TZrInt32 high = p->end - p->at >= 2 ? hex_digit(p->at[0]) : -1;
            TZrInt32 low = p->end - p->at >= 2 ? hex_digit(p->at[1]) : -1;
            if (high < 0 || low < 0) return fail(p, "string escape needs two hexadecimal digits");
            value = (TZrByte)(high * 16 + low);
            p->at += 2;
        }
        if (length == type->count) return fail(p, "string is longer than its type");
        bytes[length++] = value;
    }
    if (length != type->count) return fail(p, "string is shorter than its type");
    return expect_char(p, '"');
}

static TZrBool parse_initializer(SZrTextParser *p, SZrTextInitializer *out, TZrUInt32 typeIndex, TZrUInt64 offset) {
    /* parse_type may move the type table. */
    SZrTextType type = p->types[typeIndex];

    if (accept_word(p, "zeroinitializer")) return ZR_TRUE;
    if (type.kind == TEXT_SCALAR) {
        TZrUInt64 bits;
        skip_space(p);
        if (type.scalar == ZR_MIR_TYPE_PTR && p->at < p->end && *p->at == '@') {
            SZrMirDataRelocation *relocation;
            TZrUInt32 symbol = global_symbol(p);
            if (symbol == NONE) return ZR_FALSE;
            if (!zr_machine_reserve((void **)&out->relocations, &out->relocationCapacity, out->relocationCount + 1u,
                                    sizeof(*out->relocations))) {
                return out_of_memory(p);
            }
            relocation = &out->relocations[out->relocationCount++];
            relocation->offset = (TZrUInt32)offset;
            relocation->symbol = symbol;
            relocation->addend = 0;
            return ZR_TRUE;
        }
        if (!parse_scalar_constant(p, type.scalar, &bits)) return ZR_FALSE;
        bits = zr_mir_immediate(type.scalar, (TZrInt64)bits);
        for (TZrUInt64 i = 0u; i < type.size; ++i) out->bytes[offset + i] = (TZrByte)(bits >> (8u * i));
        return ZR_TRUE;
    }
    if (type.kind == TEXT_ARRAY) {
        skip_space(p);
        if (p->end - p->at >= 2 && p->at[0] == 'c' && p->at[1] == '"') {
            p->at += 2;
            return parse_string(p, &type, out->bytes + offset);
        }
    }
    if (!expect_char(p, type.kind == TEXT_ARRAY ? '[' : '{')) return ZR_FALSE;
    for (TZrUInt64 i = 0u; i < type.count; ++i) {
        TZrUInt32 expected = type.kind == TEXT_ARRAY ? type.element : p->fields[type.firstField + i].type;
        TZrUInt64 at = offset + (type.kind == TEXT_ARRAY ? i * p->types[type.element].size
                                                         : p->fields[type.firstField + i].offset);
        TZrUInt32 actual;
        if (i != 0u && !expect_char(p, ',')) return ZR_FALSE;
        actual = parse_type(p, 0u);
        if (actual == NONE) return ZR_FALSE;
        /* Anonymous types get a fresh index each time, so compare their shape. */
        if (p->types[actual].kind != p->types[expected].kind || p->types[actual].size != p->types[expected].size ||
            scalar_of(p, actual) != scalar_of(p, expected)) {
            return fail(p, "element type does not match");
        }
        if (!parse_initializer(p, out, actual, at)) return ZR_FALSE;
    }
    return expect_char(p, type.kind == TEXT_ARRAY ? ']' : '}');
}

static TZrBool parse_global(SZrTextParser *p) {
    SZrTextInitializer initializer;
    TZrUInt32 symbol = global_symbol(p);
    TZrUInt32 type;
    TZrUInt64 align;
    TZrBool exported = ZR_TRUE;
    TZrBool ok = ZR_FALSE;
    SZrMirData *data;

    if (symbol == NONE || !expect_char(p, '=')) return ZR_FALSE;
    for (;;) {
        if (accept_word(p, "private") || accept_word(p, "internal")) exported = ZR_FALSE;
        else if (!accept_word(p, "unnamed_addr") && !accept_word(p, "local_unnamed_addr") &&
                 !accept_word(p, "dso_local")) break;
    }
    if (!accept_word(p, "constant")) return fail_with(p, ZR_MACHINE_UNSUPPORTED, "only constant globals are supported");
    type = parse_type(p, 0u);
    if (type == NONE) return ZR_FALSE;
    memset(&initializer, 0, sizeof(initializer));
    initializer.bytes = (TZrByte *)calloc((TZrSize)p->types[type].size + 1u, 1u);
    if (initializer.bytes == ZR_NULL) return out_of_memory(p);
    align = p->types[type].align;
    if (!parse_initializer(p, &initializer, type, 0u)) goto done;
    if (accept_char(p, ',') && (!expect_word(p, "align") || !parse_integer(p, &align))) goto done;
    if (align == 0u || align > 16u || (align & (align - 1u)) != 0u) {
        fail_with(p, ZR_MACHINE_UNSUPPORTED, "global alignment is not supported");
        goto done;
    }
    data = ZrCore_MachineIr_AddData(p->module, p->module->symbols[symbol].name, exported, initializer.bytes,
                                    (TZrSize)p->types[type].size, (TZrUInt32)align);
    if (data == ZR_NULL) {
        if (p->module->outOfMemory) out_of_memory(p);
        else fail(p, "global is already defined");
        goto done;
    }
    ok = ZR_TRUE;
    for (TZrUInt32 i = 0u; i < initializer.relocationCount && ok; ++i) {
        ok = ZrCore_MachineIr_AddDataRelocation(p->module, data, initializer.relocations[i].offset,
                                                initializer.relocations[i].symbol, 0);
    }
    if (!ok) out_of_memory(p);
done:
    free(initializer.bytes);
    free(initializer.relocations);
    return ok;
}

/* --- Values --- */

static SZrTextValue *local_value(SZrTextParser *p, const TZrChar *text, TZrUInt32 length, TZrUInt32 *index) {
    SZrTextName *entry = map_find(p, &p->localNames, text, length);
    if (entry == ZR_NULL) return ZR_NULL;
    if (entry->value == NONE) {
        if (!zr_machine_reserve((void **)&p->locals, &p->localCapacity, p->localCount + 1u, sizeof(*p->locals))) {
            out_of_memory(p);
            return ZR_NULL;
        }
        memset(&p->locals[p->localCount], 0, sizeof(*p->locals));
        p->locals[p->localCount].type = NONE;
        entry->value = p->localCount++;
    }
    if (index != ZR_NULL) *index = entry->value;
    return &p->locals[entry->value];
}

static TZrUInt32 new_reg(SZrTextParser *p, EZrMirType type) {
    return ZrCore_MachineIr_NewReg(p->function, type);
}

/* Aggregate loads wait for the instruction after them: a store copies straight
 * from the source, anything else forces the value into its own frame object. */
static void flush_aggregate(SZrTextParser *p) {
    SZrTextValue *value;
    const SZrTextType *type;
    SZrMirInstruction *ins;
    TZrUInt32 object;
    if (p->pendingAggregate == NONE) return;
    value = &p->locals[p->pendingAggregate];
    type = &p->types[value->type];
    object = ZrCore_MachineIr_NewFrameObject(p->function, (TZrUInt32)type->size, type->align > 8u ? type->align : 8u);
    ins = ZrCore_MachineIr_Append(p->function, ZR_MIR_OP_COPY, ZR_MIR_TYPE_VOID);
    ins->a = ZrCore_MachineIr_FrameAddress(object, 0);
    ins->b = value->operand;
    ins->offset = (TZrInt64)type->size;
    value->operand = ZrCore_MachineIr_FrameAddress(object, 0);
    p->pendingAggregate = NONE;
}

static SZrMirInstruction *append(SZrTextParser *p, EZrMirOpcode opcode, EZrMirType type) {
    return ZrCore_MachineIr_Append(p->function, opcode, type);
}

/* Reduces base + offset to one operand. */
static SZrMirOperand settle(SZrTextParser *p, SZrTextValue value) {
    SZrMirInstruction *ins;
    TZrUInt32 reg;
    if (value.offset == 0) return value.operand;
    reg = new_reg(p, ZR_MIR_TYPE_PTR);
    ins = append(p, ZR_MIR_OP_ADD, ZR_MIR_TYPE_PTR);
    ins->dst = reg;
    ins->a = value.operand;
    ins->b = ZrCore_MachineIr_Imm(value.offset);
    return ZrCore_MachineIr_Reg(reg);
}

static TZrBool parse_value(SZrTextParser *p, EZrMirType type, SZrTextValue *out) {
    memset(out, 0, sizeof(*out));
    out->type = (TZrUInt32)type;
    skip_space(p);
    if (p->at < p->end && *p->at == '%') {
        const TZrChar *text;
        TZrUInt32 length;
        SZrTextValue *local;
        if (!sigil_name(p, '%', &text, &length)) return ZR_FALSE;
        local = local_value(p, text, length, ZR_NULL);
        if (local == ZR_NULL) return ZR_FALSE;
        if (local->type == NONE) {
            /* Used before its definition in file order; the verifier checks dominance. */
            local->type = (TZrUInt32)type;
            local->operand = ZrCore_MachineIr_Reg(new_reg(p, type));
        }
        if (local->type != (TZrUInt32)type) return fail(p, "value has a different type");
        *out = *local;
        return ZR_TRUE;
    }
    if (type == ZR_MIR_TYPE_PTR && p->at < p->end && *p->at == '@') {
        TZrUInt32 symbol = global_symbol(p);
        out->operand = ZrCore_MachineIr_SymbolAddress(symbol);
        return (TZrBool)(symbol != NONE);
    }
    {
        TZrUInt64 bits;
        if (!parse_scalar_constant(p, type, &bits)) return ZR_FALSE;
        out->operand = ZrCore_MachineIr_Imm((TZrInt64)zr_mir_immediate(type, (TZrInt64)bits));
        return ZR_TRUE;
    }
}

static TZrBool parse_operand(SZrTextParser *p, EZrMirType type, SZrMirOperand *operand) {
    SZrTextValue value;
    if (type == ZR_MIR_TYPE_VOID || !parse_value(p, type, &value)) return ZR_FALSE;
    *operand = settle(p, value);
    return ZR_TRUE;
}

typedef struct SZrTextResult {
    const TZrChar *name;        /* null when the instruction has no result */
    TZrUInt32 length;
} SZrTextResult;

/* Register that receives a scalar result. */
static TZrUInt32 define_reg(SZrTextParser *p, const SZrTextResult *result, EZrMirType type) {
    SZrTextValue *local;
    if (result->name == ZR_NULL) {
        fail(p, "result is not named");
        return NONE;
    }
    local = local_value(p, result->name, result->length, ZR_NULL);
    if (local == ZR_NULL) return NONE;
    if (local->defined || (local->type != NONE && local->type != (TZrUInt32)type)) {
        fail(p, "name is already defined or has a different type");
        return NONE;
    }
    if (local->type == NONE) {
        local->type = (TZrUInt32)type;
        local->operand = ZrCore_MachineIr_Reg(new_reg(p, type));
    }
    local->defined = ZR_TRUE;
    return local->operand.index;
}

/* Binds a result that needs no instruction, such as a frame address. */
static TZrUInt32 define_value(SZrTextParser *p, const SZrTextResult *result, SZrTextValue value) {
    TZrUInt32 index = NONE;
    SZrTextValue *local;
    if (result->name == ZR_NULL) {
        fail(p, "result is not named");
        return NONE;
    }
    local = local_value(p, result->name, result->length, &index);
    if (local == ZR_NULL) return NONE;
    if (local->defined) {
        fail(p, "name is already defined");
        return NONE;
    }
    if (local->type != NONE) {
        /* An earlier use already owns a register. */
        SZrMirOperand source;
        SZrMirInstruction *ins;
        if (local->type != value.type || scalar_of(p, value.type) == ZR_MIR_TYPE_VOID) {
            fail(p, "name has a different type");
            return NONE;
        }
        source = settle(p, value);
        ins = append(p, ZR_MIR_OP_MOV, scalar_of(p, value.type));
        ins->dst = p->locals[index].operand.index;
        ins->a = source;
        p->locals[index].defined = ZR_TRUE;
        return index;
    }
    value.defined = ZR_TRUE;
    *local = value;
    return index;
}

static TZrUInt32 parse_label(SZrTextParser *p) {
    const TZrChar *text;
    TZrUInt32 length;
    SZrTextName *entry;
    if (!expect_word(p, "label") || !sigil_name(p, '%', &text, &length)) return NONE;
    entry = map_find(p, &p->labelNames, text, length);
    if (entry == ZR_NULL) return NONE;
    if (entry->value == NONE) entry->value = ZrCore_MachineIr_NewBlock(p->function);
    return entry->value;
}

/* Access alignment does not change the encoding on any supported target. */
static TZrBool parse_alignment(SZrTextParser *p, TZrUInt64 *align) {
    TZrUInt64 ignored;
    if (!accept_char(p, ',')) return ZR_TRUE;
    return (TZrBool)(expect_word(p, "align") && parse_integer(p, align != ZR_NULL ? align : &ignored));
}

/* --- Instructions --- */

static TZrBool parse_load(SZrTextParser *p, const SZrTextResult *result) {
    /* Every load is kept as written, so "volatile" asks for nothing more. */
    TZrBool isVolatile = accept_word(p, "volatile");
    TZrUInt32 type = parse_type(p, 0u);
    SZrTextValue address;
    ZR_UNUSED_PARAMETER(isVolatile);
    if (type == NONE || !expect_char(p, ',') || !expect_word(p, "ptr") ||
        !parse_value(p, ZR_MIR_TYPE_PTR, &address) || !parse_alignment(p, ZR_NULL)) {
        return ZR_FALSE;
    }
    if (p->types[type].kind != TEXT_SCALAR) {
        SZrTextValue value;
        if (p->types[type].size > 4096u) return fail_with(p, ZR_MACHINE_UNSUPPORTED, "aggregate is too large to load");
        memset(&value, 0, sizeof(value));
        value.operand = settle(p, address);
        value.type = type;
        p->pendingAggregate = define_value(p, result, value);
        return (TZrBool)(p->pendingAggregate != NONE);
    } else {
        EZrMirType scalar = p->types[type].scalar;
        TZrUInt32 reg = scalar == ZR_MIR_TYPE_VOID ? NONE : define_reg(p, result, scalar);
        SZrMirInstruction *ins;
        if (reg == NONE) return fail(p, "load needs a value type");
        ins = append(p, ZR_MIR_OP_LOAD, scalar);
        ins->dst = reg;
        ins->a = address.operand;
        ins->offset = address.offset;
        return ZR_TRUE;
    }
}

static TZrBool parse_store_aggregate(SZrTextParser *p, TZrUInt32 type) {
    const TZrChar *text;
    TZrUInt32 length;
    TZrUInt32 index = NONE;
    SZrTextValue address;
    SZrMirOperand destination;
    SZrMirInstruction *ins;

    if (!sigil_name(p, '%', &text, &length) || local_value(p, text, length, &index) == ZR_NULL) return ZR_FALSE;
    if (!p->locals[index].defined || p->locals[index].type != type) return fail(p, "aggregate has a different type");
    if (p->locals[index].consumed) return fail_with(p, ZR_MACHINE_UNSUPPORTED, "aggregate value is stored twice");
    if (p->pendingAggregate == index) {
        p->locals[index].consumed = ZR_TRUE;
        p->pendingAggregate = NONE;
    } else {
        flush_aggregate(p);
    }
    if (!expect_char(p, ',') || !expect_word(p, "ptr") || !parse_value(p, ZR_MIR_TYPE_PTR, &address) ||
        !parse_alignment(p, ZR_NULL)) {
        return ZR_FALSE;
    }
    destination = settle(p, address);
    ins = append(p, ZR_MIR_OP_COPY, ZR_MIR_TYPE_VOID);
    ins->a = destination;
    ins->b = p->locals[index].operand;
    ins->offset = (TZrInt64)p->types[type].size;
    return ZR_TRUE;
}

static TZrBool parse_store(SZrTextParser *p) {
    TZrUInt32 type = parse_type(p, 0u);
    SZrMirOperand source;
    SZrTextValue address;
    SZrMirInstruction *ins;
    if (type == NONE) return ZR_FALSE;
    if (p->types[type].kind != TEXT_SCALAR) return parse_store_aggregate(p, type);
    flush_aggregate(p);
    if (!parse_operand(p, p->types[type].scalar, &source) || !expect_char(p, ',') || !expect_word(p, "ptr") ||
        !parse_value(p, ZR_MIR_TYPE_PTR, &address) || !parse_alignment(p, ZR_NULL)) {
        return fail(p, "store needs a scalar or a named aggregate");
    }
    ins = append(p, ZR_MIR_OP_STORE, p->types[type].scalar);
    ins->a = source;
    ins->b = address.operand;
    ins->offset = address.offset;
    return ZR_TRUE;
}

static TZrBool parse_alloca(SZrTextParser *p, const SZrTextResult *result) {
    TZrUInt32 type = parse_type(p, 0u);
    TZrUInt64 align;
    SZrTextValue value;
    if (type == NONE) return ZR_FALSE;
    align = p->types[type].align;
    if (!parse_alignment(p, &align)) return ZR_FALSE;
    if (align == 0u || align > 16u || (align & (align - 1u)) != 0u || p->types[type].size > (1u << 20)) {
        return fail_with(p, ZR_MACHINE_UNSUPPORTED, "stack object size or alignment is not supported");
    }
    memset(&value, 0, sizeof(value));
    value.operand = ZrCore_MachineIr_FrameAddress(
            ZrCore_MachineIr_NewFrameObject(p->function, (TZrUInt32)p->types[type].size, (TZrUInt32)align), 0);
    value.type = ZR_MIR_TYPE_PTR;
    return (TZrBool)(define_value(p, result, value) != NONE);
}

static TZrBool parse_getelementptr(SZrTextParser *p, const SZrTextResult *result) {
    TZrUInt32 type;
    SZrTextValue address;
    TZrInt64 offset = 0;
    TZrUInt32 dynamic = NONE;
    TZrBool first = ZR_TRUE;

    while (accept_word(p, "inbounds") || accept_word(p, "nuw") || accept_word(p, "nusw")) {}
    type = parse_type(p, 0u);
    if (type == NONE || !expect_char(p, ',') || !expect_word(p, "ptr") || !parse_value(p, ZR_MIR_TYPE_PTR, &address)) {
        return ZR_FALSE;
    }
    while (accept_char(p, ',')) {
        EZrMirType indexType = parse_scalar(p);
        SZrTextValue index;
        TZrInt64 constant;
        TZrUInt64 scale;
        if ((indexType != ZR_MIR_TYPE_I32 && indexType != ZR_MIR_TYPE_I64) || !parse_value(p, indexType, &index)) {
            return fail(p, "address index needs i32 or i64");
        }
        constant = indexType == ZR_MIR_TYPE_I32 ? (TZrInt64)(TZrInt32)(TZrUInt32)index.operand.imm : index.operand.imm;
        if (!first && p->types[type].kind == TEXT_STRUCT) {
            if (index.operand.kind != ZR_MIR_OPERAND_IMM || constant < 0 || (TZrUInt64)constant >= p->types[type].count) {
                return fail(p, "structure index is invalid");
            }
            offset += (TZrInt64)p->fields[p->types[type].firstField + (TZrUInt32)constant].offset;
            type = p->fields[p->types[type].firstField + (TZrUInt32)constant].type;
            continue;
        }
        if (!first) {
            if (p->types[type].kind != TEXT_ARRAY) return fail(p, "address index goes into a scalar");
            type = p->types[type].element;
        }
        first = ZR_FALSE;
        scale = p->types[type].size;
        if (index.operand.kind == ZR_MIR_OPERAND_IMM) {
            if (constant > INT32_MAX || constant < INT32_MIN) return fail_with(p, ZR_MACHINE_RANGE, "address index is too large");
            offset += constant * (TZrInt64)scale;
        } else {
            SZrMirInstruction *ins;
            TZrUInt32 scaled = new_reg(p, ZR_MIR_TYPE_I64);
            SZrMirOperand source = index.operand;
            if (indexType == ZR_MIR_TYPE_I32) {
                TZrUInt32 wide = new_reg(p, ZR_MIR_TYPE_I64);
                ins = append(p, ZR_MIR_OP_SEXT, ZR_MIR_TYPE_I64);
                ins->sourceType = ZR_MIR_TYPE_I32;
                ins->dst = wide;
                ins->a = source;
                source = ZrCore_MachineIr_Reg(wide);
            }
            ins = append(p, ZR_MIR_OP_MUL, ZR_MIR_TYPE_I64);
            ins->dst = scaled;
            ins->a = source;
            ins->b = ZrCore_MachineIr_Imm((TZrInt64)scale);
            if (dynamic != NONE) {
                TZrUInt32 sum = new_reg(p, ZR_MIR_TYPE_I64);
                ins = append(p, ZR_MIR_OP_ADD, ZR_MIR_TYPE_I64);
                ins->dst = sum;
                ins->a = ZrCore_MachineIr_Reg(dynamic);
                ins->b = ZrCore_MachineIr_Reg(scaled);
                scaled = sum;
            }
            dynamic = scaled;
        }
    }
    if (dynamic != NONE) {
        SZrMirOperand base = settle(p, address);
        SZrMirInstruction *ins;
        TZrUInt32 reg = new_reg(p, ZR_MIR_TYPE_PTR);
        ins = append(p, ZR_MIR_OP_ADD, ZR_MIR_TYPE_PTR);
        ins->dst = reg;
        ins->a = base;
        ins->b = ZrCore_MachineIr_Reg(dynamic);
        address.operand = ZrCore_MachineIr_Reg(reg);
        address.offset = 0;
    }
    /* Frame and symbol operands carry an offset themselves. */
    if (address.operand.kind == ZR_MIR_OPERAND_REG) address.offset += offset;
    else address.operand.imm += offset;
    if (address.offset > INT32_MAX || address.offset < INT32_MIN || address.operand.imm > INT32_MAX ||
        address.operand.imm < INT32_MIN) {
        return fail_with(p, ZR_MACHINE_RANGE, "address offset is too large");
    }
    address.type = ZR_MIR_TYPE_PTR;
    address.consumed = ZR_FALSE;
    return (TZrBool)(define_value(p, result, address) != NONE);
}

typedef struct SZrTextBinary {
    const TZrChar *name;
    EZrMirOpcode opcode;
} SZrTextBinary;

static TZrBool parse_binary(SZrTextParser *p, const SZrTextResult *result, EZrMirOpcode opcode) {
    EZrMirType type;
    SZrMirOperand left;
    SZrMirOperand right;
    TZrUInt32 reg;
    SZrMirInstruction *ins;
    while (accept_word(p, "nsw") || accept_word(p, "nuw") || accept_word(p, "exact") || accept_word(p, "disjoint")) {}
    type = parse_scalar(p);
    if (!parse_operand(p, type, &left) || !expect_char(p, ',') || !parse_operand(p, type, &right)) {
        return fail(p, "invalid operand");
    }
    reg = define_reg(p, result, type);
    if (reg == NONE) return ZR_FALSE;
    ins = append(p, opcode, type);
    ins->dst = reg;
    ins->a = left;
    ins->b = right;
    return ZR_TRUE;
}

static TZrBool parse_compare(SZrTextParser *p, const SZrTextResult *result, TZrBool isFloat) {
    static const TZrChar *const INTS[] = {"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"};
    static const TZrChar *const FLOATS[] = {"oeq", "une", "olt", "ole", "ogt", "oge"};
    const TZrChar *const *names = isFloat ? FLOATS : INTS;
    TZrUInt32 count = isFloat ? 6u : 10u;
    TZrUInt32 predicate = 0u;
    EZrMirType type;
    SZrMirOperand left;
    SZrMirOperand right;
    TZrUInt32 reg;
    SZrMirInstruction *ins;

    while (predicate < count && !accept_word(p, names[predicate])) ++predicate;
    if (predicate == count) return fail_with(p, ZR_MACHINE_UNSUPPORTED, "compare predicate is not supported");
    type = parse_scalar(p);
    if (!parse_operand(p, type, &left) || !expect_char(p, ',') || !parse_operand(p, type, &right)) {
        return fail(p, "invalid operand");
    }
    reg = define_reg(p, result, ZR_MIR_TYPE_I1);
    if (reg == NONE) return ZR_FALSE;
    ins = append(p, isFloat ? ZR_MIR_OP_FCMP : ZR_MIR_OP_ICMP, type);
    ins->predicate = (EZrMirPredicate)(predicate + (isFloat ? (TZrUInt32)ZR_MIR_FEQ : 0u));
    ins->dst = reg;
    ins->a = left;
    ins->b = right;
    return ZR_TRUE;
}

static TZrBool parse_conversion(SZrTextParser *p, const SZrTextResult *result, EZrMirOpcode opcode) {
    EZrMirType from = parse_scalar(p);
    EZrMirType to;
    SZrMirOperand source;
    TZrUInt32 reg;
    SZrMirInstruction *ins;
    if (!parse_operand(p, from, &source) || !expect_word(p, "to")) return fail(p, "invalid operand");
    to = parse_scalar(p);
    reg = p->status == ZR_MACHINE_OK ? define_reg(p, result, to) : NONE;
    if (reg == NONE) return ZR_FALSE;
    ins = append(p, opcode, to);
    ins->sourceType = from;
    ins->dst = reg;
    ins->a = source;
    return ZR_TRUE;
}

static TZrBool parse_select(SZrTextParser *p, const SZrTextResult *result) {
    SZrMirOperand operands[3];
    EZrMirType type;
    TZrUInt32 reg;
    SZrMirInstruction *ins;
    if (!expect_word(p, "i1") || !parse_operand(p, ZR_MIR_TYPE_I1, &operands[0]) || !expect_char(p, ',')) return ZR_FALSE;
    type = parse_scalar(p);
    if (!parse_operand(p, type, &operands[1]) || !expect_char(p, ',') || parse_scalar(p) != type ||
        !parse_operand(p, type, &operands[2])) {
        return fail(p, "select operands do not match");
    }
    reg = define_reg(p, result, type);
    if (reg == NONE) return ZR_FALSE;
    ins = append(p, ZR_MIR_OP_SELECT, type);
    ins->dst = reg;
    ins->a = operands[0];
    ins->b = operands[1];
    ins->c = operands[2];
    return ZR_TRUE;
}

#define MAX_CALL_ARGUMENTS 64u

static TZrBool parse_call(SZrTextParser *p, const SZrTextResult *result) {
    SZrMirOperand arguments[MAX_CALL_ARGUMENTS];
    EZrMirType types[MAX_CALL_ARGUMENTS];
    TZrUInt32 count = 0u;
    TZrUInt32 returnType = parse_type(p, 0u);
    EZrMirType scalar;
    SZrMirOperand callee;
    TZrUInt32 reg = NONE;
    SZrMirInstruction *ins;

    if (returnType == NONE) return ZR_FALSE;
    if (p->types[returnType].kind != TEXT_SCALAR) return fail_with(p, ZR_MACHINE_UNSUPPORTED, "aggregate returns are not supported");
    scalar = p->types[returnType].scalar;
    skip_space(p);
    if (p->at < p->end && *p->at == '@') {
        callee = ZrCore_MachineIr_SymbolAddress(global_symbol(p));
        if (callee.index == NONE) return ZR_FALSE;
    } else if (!parse_operand(p, ZR_MIR_TYPE_PTR, &callee)) {
        return ZR_FALSE;
    }
    if (!expect_char(p, '(')) return ZR_FALSE;
    if (!accept_char(p, ')')) {
        do {
            if (count == MAX_CALL_ARGUMENTS) return fail_with(p, ZR_MACHINE_UNSUPPORTED, "call has too many arguments");
            types[count] = parse_scalar(p);
            /* Narrow values are always held this way. */
            (void)accept_word(p, "zeroext");
            if (!parse_operand(p, types[count], &arguments[count])) return fail(p, "invalid argument");
            ++count;
        } while (accept_char(p, ','));
        if (!expect_char(p, ')')) return ZR_FALSE;
    }
    if (result->name != ZR_NULL) {
        if (scalar == ZR_MIR_TYPE_VOID) return fail(p, "void call has a result");
        reg = define_reg(p, result, scalar);
        if (reg == NONE) return ZR_FALSE;
    }
    ins = append(p, ZR_MIR_OP_CALL, scalar);
    ins->dst = reg;
    ins->a = callee;
    for (TZrUInt32 i = 0u; i < count; ++i) ZrCore_MachineIr_AppendExtra(p->function, arguments[i], types[i], NONE);
    return ZR_TRUE;
}

static TZrBool parse_branch(SZrTextParser *p) {
    SZrMirInstruction *ins;
    SZrMirOperand condition;
    TZrUInt32 taken;
    TZrUInt32 other;
    if (!accept_word(p, "i1")) {
        taken = parse_label(p);
        if (taken == NONE) return ZR_FALSE;
        ins = append(p, ZR_MIR_OP_BR, ZR_MIR_TYPE_VOID);
        ins->target0 = taken;
        return ZR_TRUE;
    }
    if (!parse_operand(p, ZR_MIR_TYPE_I1, &condition) || !expect_char(p, ',')) return ZR_FALSE;
    taken = parse_label(p);
    if (taken == NONE || !expect_char(p, ',')) return ZR_FALSE;
    other = parse_label(p);
    if (other == NONE) return ZR_FALSE;
    ins = append(p, ZR_MIR_OP_CONDBR, ZR_MIR_TYPE_VOID);
    ins->a = condition;
    ins->target0 = taken;
    ins->target1 = other;
    return ZR_TRUE;
}

static TZrBool parse_switch(SZrTextParser *p) {
    EZrMirType type = parse_scalar(p);
    SZrMirOperand value;
    TZrUInt32 fallback;
    SZrMirInstruction *ins;
    if (!parse_operand(p, type, &value) || !expect_char(p, ',')) return fail(p, "invalid switch value");
    fallback = parse_label(p);
    if (fallback == NONE || !expect_char(p, '[')) return ZR_FALSE;
    ins = append(p, ZR_MIR_OP_SWITCH, type);
    ins->a = value;
    ins->target0 = fallback;
    while (!accept_char(p, ']')) {
        TZrUInt64 bits;
        TZrUInt32 target;
        if (parse_scalar(p) != type || !parse_integer(p, &bits) || !expect_char(p, ',')) {
            return fail(p, "invalid switch case");
        }
        target = parse_label(p);
        if (target == NONE) return ZR_FALSE;
        ZrCore_MachineIr_AppendExtra(p->function, ZrCore_MachineIr_Imm((TZrInt64)zr_mir_immediate(type, (TZrInt64)bits)),
                                     type, target);
    }
    return ZR_TRUE;
}

static TZrBool parse_return(SZrTextParser *p) {
    TZrUInt32 type = parse_type(p, 0u);
    SZrMirOperand value = {ZR_MIR_OPERAND_NONE, 0u, 0};
    SZrMirInstruction *ins;
    if (type == NONE) return ZR_FALSE;
    if (type != (TZrUInt32)ZR_MIR_TYPE_VOID && !parse_operand(p, scalar_of(p, type), &value)) {
        return fail(p, "invalid return value");
    }
    ins = append(p, ZR_MIR_OP_RET, scalar_of(p, type));
    ins->a = value;
    return ZR_TRUE;
}

static TZrBool parse_instruction(SZrTextParser *p) {
    static const SZrTextBinary BINARIES[] = {
            {"add", ZR_MIR_OP_ADD},   {"sub", ZR_MIR_OP_SUB},   {"mul", ZR_MIR_OP_MUL},   {"sdiv", ZR_MIR_OP_SDIV},
            {"udiv", ZR_MIR_OP_UDIV}, {"srem", ZR_MIR_OP_SREM}, {"urem", ZR_MIR_OP_UREM}, {"and", ZR_MIR_OP_AND},
            {"or", ZR_MIR_OP_OR},     {"xor", ZR_MIR_OP_XOR},   {"shl", ZR_MIR_OP_SHL},   {"lshr", ZR_MIR_OP_LSHR},
            {"ashr", ZR_MIR_OP_ASHR}, {"fadd", ZR_MIR_OP_FADD}, {"fsub", ZR_MIR_OP_FSUB}, {"fmul", ZR_MIR_OP_FMUL},
            {"fdiv", ZR_MIR_OP_FDIV}};
    static const SZrTextBinary CONVERSIONS[] = {
            {"zext", ZR_MIR_OP_ZEXT},       {"sext", ZR_MIR_OP_SEXT},       {"trunc", ZR_MIR_OP_TRUNC},
            {"bitcast", ZR_MIR_OP_BITCAST}, {"ptrtoint", ZR_MIR_OP_BITCAST}, {"inttoptr", ZR_MIR_OP_BITCAST},
            {"sitofp", ZR_MIR_OP_SITOFP},   {"uitofp", ZR_MIR_OP_UITOFP},   {"fptosi", ZR_MIR_OP_FPTOSI},
            {"fptoui", ZR_MIR_OP_FPTOUI}};
    SZrTextResult result = {ZR_NULL, 0u};

    skip_space(p);
    if (p->at < p->end && *p->at == '%') {
        if (!sigil_name(p, '%', &result.name, &result.length) || !expect_char(p, '=')) return ZR_FALSE;
    }
    if (accept_word(p, "store")) {
        return result.name == ZR_NULL ? parse_store(p) : fail(p, "store has no result");
    }
    flush_aggregate(p);
    if (accept_word(p, "load")) return parse_load(p, &result);
    if (accept_word(p, "getelementptr")) return parse_getelementptr(p, &result);
    if (accept_word(p, "alloca")) return parse_alloca(p, &result);
    if (accept_word(p, "icmp")) return parse_compare(p, &result, ZR_FALSE);
    if (accept_word(p, "fcmp")) return parse_compare(p, &result, ZR_TRUE);
    if (accept_word(p, "select")) return parse_select(p, &result);
    if (accept_word(p, "call")) return parse_call(p, &result);
    for (TZrUInt32 i = 0u; i < sizeof(BINARIES) / sizeof(BINARIES[0]); ++i) {
        if (accept_word(p, BINARIES[i].name)) return parse_binary(p, &result, BINARIES[i].opcode);
    }
    for (TZrUInt32 i = 0u; i < sizeof(CONVERSIONS) / sizeof(CONVERSIONS[0]); ++i) {
        if (accept_word(p, CONVERSIONS[i].name)) return parse_conversion(p, &result, CONVERSIONS[i].opcode);
    }
    if (result.name != ZR_NULL) return fail_with(p, ZR_MACHINE_UNSUPPORTED, "instruction is not supported");
    p->blockOpen = ZR_FALSE;
    if (accept_word(p, "br")) return parse_branch(p);
    if (accept_word(p, "switch")) return parse_switch(p);
    if (accept_word(p, "ret")) return parse_return(p);
    if (accept_word(p, "unreachable")) {
        (void)append(p, ZR_MIR_OP_UNREACHABLE, ZR_MIR_TYPE_VOID);
        return ZR_TRUE;
    }
    return fail_with(p, ZR_MACHINE_UNSUPPORTED, "instruction is not supported");
}

static TZrBool parse_function(SZrTextParser *p) {
    EZrMirType parameterTypes[MAX_CALL_ARGUMENTS];
    const TZrChar *parameterNames[MAX_CALL_ARGUMENTS];
    TZrUInt32 parameterLengths[MAX_CALL_ARGUMENTS];
    TZrUInt32 count = 0u;
    TZrBool exported = ZR_TRUE;
    TZrUInt32 returnType;
    TZrUInt32 symbol;

    for (;;) {
        if (accept_word(p, "internal") || accept_word(p, "private")) exported = ZR_FALSE;
        else if (!accept_word(p, "dso_local") && !accept_word(p, "dllexport")) break;
    }
    returnType = parse_type(p, 0u);
    if (returnType == NONE) return ZR_FALSE;
    if (p->types[returnType].kind != TEXT_SCALAR) return fail_with(p, ZR_MACHINE_UNSUPPORTED, "aggregate returns are not supported");
    symbol = global_symbol(p);
    if (symbol == NONE || !expect_char(p, '(')) return ZR_FALSE;
    if (!accept_char(p, ')')) {
        do {
            if (count == MAX_CALL_ARGUMENTS) return fail_with(p, ZR_MACHINE_UNSUPPORTED, "function has too many parameters");
            parameterTypes[count] = parse_scalar(p);
            if (p->status != ZR_MACHINE_OK || !sigil_name(p, '%', &parameterNames[count], &parameterLengths[count])) {
                return ZR_FALSE;
            }
            ++count;
        } while (accept_char(p, ','));
        if (!expect_char(p, ')')) return ZR_FALSE;
    }
    if (!expect_char(p, '{')) return ZR_FALSE;

    p->function = ZrCore_MachineIr_AddFunction(p->module, p->module->symbols[symbol].name, exported,
                                               p->types[returnType].scalar, parameterTypes, count);
    if (p->function == ZR_NULL) {
        return p->module->outOfMemory ? out_of_memory(p) : fail(p, "function is already defined");
    }
    map_clear(&p->localNames);
    map_clear(&p->labelNames);
    p->localCount = 0u;
    p->pendingAggregate = NONE;
    p->blockOpen = ZR_FALSE;
    for (TZrUInt32 i = 0u; i < count; ++i) {
        SZrTextResult name;
        SZrTextValue value;
        name.name = parameterNames[i];
        name.length = parameterLengths[i];
        memset(&value, 0, sizeof(value));
        value.operand = ZrCore_MachineIr_Reg(i);
        value.type = (TZrUInt32)parameterTypes[i];
        if (define_value(p, &name, value) == NONE) return ZR_FALSE;
    }
    while (!accept_char(p, '}')) {
        TZrUInt32 length = peek_word(p);
        if (length != 0u && p->at + length < p->end && p->at[length] == ':') {
            SZrTextName *entry = map_find(p, &p->labelNames, p->at, length);
            if (entry == ZR_NULL) return ZR_FALSE;
            if (p->blockOpen) return fail(p, "block has no terminator");
            if (entry->value == NONE) entry->value = ZrCore_MachineIr_NewBlock(p->function);
            else if (p->function->blocks[entry->value].placed) return fail(p, "label is already defined");
            ZrCore_MachineIr_BeginBlock(p->function, entry->value);
            p->at += length + 1u;
            p->blockOpen = ZR_TRUE;
            continue;
        }
        if (!p->blockOpen) {
            if (p->function->blockOrderCount != 0u) return fail(p, "instruction is outside a block");
            ZrCore_MachineIr_BeginBlock(p->function, ZrCore_MachineIr_NewBlock(p->function));
            p->blockOpen = ZR_TRUE;
        }
        if (!parse_instruction(p)) return ZR_FALSE;
        if (p->function->outOfMemory) return out_of_memory(p);
    }
    if (p->blockOpen) return fail(p, "block has no terminator");
    for (TZrUInt32 i = 0u; i < p->labelNames.capacity; ++i) {
        const SZrTextName *entry = &p->labelNames.entries[i];
        if (entry->text != ZR_NULL && !p->function->blocks[entry->value].placed) {
            p->at = entry->text;
            return fail(p, "label is not defined");
        }
    }
    return ZR_TRUE;
}

static TZrBool parse_module(SZrTextParser *p) {
    for (;;) {
        skip_space(p);
        if (p->at >= p->end) return ZR_TRUE;
        if (*p->at == '@') {
            if (!parse_global(p)) return ZR_FALSE;
        } else if (*p->at == '%') {
            const TZrChar *text;
            TZrUInt32 length;
            TZrUInt32 type;
            SZrTextName *entry;
            if (!sigil_name(p, '%', &text, &length) || !expect_char(p, '=') || !expect_word(p, "type")) return ZR_FALSE;
            type = parse_type(p, 0u);
            if (type == NONE) return ZR_FALSE;
            entry = map_find(p, &p->typeNames, text, length);
            if (entry == ZR_NULL) return ZR_FALSE;
            if (entry->value != NONE) return fail(p, "type is already defined");
            entry->value = type;
        } else if (accept_word(p, "define")) {
            if (!parse_function(p)) return ZR_FALSE;
        } else if (accept_word(p, "declare") || accept_word(p, "source_filename") || accept_word(p, "target")) {
            /* Calls carry their own signature, and the caller picks the target. */
            while (p->at < p->end && *p->at != '\n') ++p->at;
        } else {
            return fail_with(p, ZR_MACHINE_UNSUPPORTED, "module entry is not supported");
        }
        if (p->status != ZR_MACHINE_OK) return ZR_FALSE;
    }
}

EZrMachineStatus ZrCore_MachineIr_ParseText(const TZrChar *text, TZrSize length, SZrMirModule *module,
                                            SZrMachineDiagnostic *diagnostic) {
    SZrTextParser parser;
    EZrMachineStatus status;

    if (text == ZR_NULL || module == ZR_NULL) {
        return zr_machine_fail(diagnostic, ZR_MACHINE_INVALID_ARGUMENT, NONE, NONE, "text and module are required");
    }
    memset(module, 0, sizeof(*module));
    memset(&parser, 0, sizeof(parser));
    parser.begin = text;
    parser.at = text;
    parser.end = text + length;
    parser.module = module;
    parser.pendingAggregate = NONE;
    if (!init_types(&parser) || !parse_module(&parser)) (void)fail(&parser, "invalid text");
    status = parser.status;
    if (status != ZR_MACHINE_OK) {
        TZrUInt32 line = 1u;
        for (const TZrChar *c = text; c < parser.failedAt; ++c) line += *c == '\n' ? 1u : 0u;
        zr_machine_fail(diagnostic, status, module->functionCount == 0u ? NONE : module->functionCount - 1u, NONE,
                        parser.message);
        if (diagnostic != ZR_NULL) diagnostic->line = line;
        ZrCore_MachineIr_Free(module);
    }
    free(parser.types);
    free(parser.fields);
    free(parser.typeNames.entries);
    free(parser.localNames.entries);
    free(parser.labelNames.entries);
    free(parser.locals);
    return status == ZR_MACHINE_OK ? zr_machine_succeed(diagnostic) : status;
}
