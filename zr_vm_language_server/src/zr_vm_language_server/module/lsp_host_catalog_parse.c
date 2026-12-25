/* Turns an interface description into contract-only descriptors. They have no callback and cannot be run. */
#include "module/lsp_host_catalog.h"
#include "zr_vm_common/zr_meta_conf.h"
#include "zr_vm_core/artifact_schema.h"
#include "cJSON/cJSON.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define ZIRCON "zircon"
#define COUNT(items) (sizeof(items) / sizeof(*(items)))

/* Every table lives as long as the catalog, so the tables are one list of blocks. */
typedef union HostBlock {
    union HostBlock *next;
    double number;
    void *pointer;
    long long integer;
} HostBlock;
struct ZrLspHostCatalog {
    char origin[48];
    cJSON *json;
    HostBlock *blocks;
    size_t count;
    int empty;
    ZrLibModuleDescriptor *modules;
};

static cJSON *field(const cJSON *o, const char *k) { return cJSON_GetObjectItemCaseSensitive(o, k); }
static const char *str(const cJSON *o, const char *k) { return cJSON_GetStringValue(field(o, k)); }
static const char *type(const cJSON *o, const char *k) { return str(field(o, k), "type_name"); }
static const char *type_or_any(const cJSON *o, const char *k) {
    const char *name = type(o, k);
    return name && *name ? name : "any";
}
static TZrBool flag(const cJSON *o, const char *k) { return cJSON_IsTrue(field(o, k)) ? ZR_TRUE : ZR_FALSE; }
static size_t length(const cJSON *array) {
    return cJSON_IsArray(array) ? (size_t)cJSON_GetArraySize(array) : 0u;
}
static int find(const char *const *names, size_t count, const char *name) {
    for (size_t i = 0; name && i < count; ++i)
        if (names[i] && !strcmp(names[i], name))
            return (int)i;
    return -1;
}

static void *table(ZrLspHostCatalog *c, size_t count, size_t size) {
    HostBlock *block = count < SIZE_MAX / size - 1 ? calloc(1, sizeof(*block) + (count + 1) * size) : NULL;
    if (!block)
        return NULL;
    block->next = c->blocks;
    c->blocks = block;
    return block + 1;
}

/* A row without a name cannot be used from source. It is skipped, so one bad member does not hide its type. */
#define EACH_NAMED(item, array) \
    cJSON_ArrayForEach(item, array) if (str(item, "name") && *str(item, "name"))

static int strings(ZrLspHostCatalog *c, const cJSON *array, const TZrChar *const **out, TZrSize *count) {
    const TZrChar **names = table(c, length(array), sizeof(*names));
    const cJSON *item;
    if (!names)
        return 0;
    cJSON_ArrayForEach(item, array) {
        const char *name = cJSON_GetStringValue(item);
        if (name && *name)
            names[(*count)++] = name;
    }
    *out = names;
    return 1;
}

static int generics(ZrLspHostCatalog *c, const cJSON *owner, const ZrLibGenericParameterDescriptor **out,
                    TZrSize *count) {
    const cJSON *array = field(owner, "generic_parameters"), *item;
    ZrLibGenericParameterDescriptor *rows = table(c, length(array), sizeof(*rows));
    *out = rows;
    if (!rows)
        return 0;
    EACH_NAMED(item, array) {
        ZrLibGenericParameterDescriptor *row = rows + (*count)++;
        row->name = str(item, "name");
        row->documentation = str(item, "documentation");
        if (!strings(c, field(item, "constraints"), &row->constraintTypeNames, &row->constraintTypeCount))
            return 0;
    }
    return 1;
}

static int parameters(ZrLspHostCatalog *c, const cJSON *owner, const ZrLibParameterDescriptor **out, TZrSize *count) {
    static const char *const modes[] = {NULL, "in", "out", "ref"};
    const cJSON *array = field(owner, "parameters"), *item;
    ZrLibParameterDescriptor *rows = table(c, length(array), sizeof(*rows));
    *out = rows;
    if (!rows)
        return 0;
    cJSON_ArrayForEach(item, array) {
        ZrLibParameterDescriptor *row = rows + (*count)++;
        int mode = find(modes, COUNT(modes), str(item, "passing_mode"));
        row->name = str(item, "name");
        row->typeName = type(item, "type_ref");
        row->documentation = str(item, "documentation");
        row->passingMode = mode > 0 ? (EZrLibParameterPassingMode)mode : ZR_LIB_PARAMETER_PASSING_MODE_VALUE;
        if (!row->name || !row->typeName)
            return 0;
    }
    return 1;
}

/* Older publications have no counts. They take exactly the listed parameters. */
static TZrUInt16 arity(const cJSON *callable, const char *key, TZrSize fallback) {
    const cJSON *value = field(callable, key);
    if (cJSON_IsNumber(value) && value->valuedouble >= 0 && value->valuedouble <= UINT16_MAX)
        return (TZrUInt16)value->valuedouble;
    return (TZrUInt16)(fallback < UINT16_MAX ? fallback : UINT16_MAX);
}
#define CALLABLE(c, row, item)                                                                   \
    (parameters((c), (item), &(row)->parameters, &(row)->parameterCount) &&                      \
     generics((c), (item), &(row)->genericParameters, &(row)->genericParameterCount) &&          \
     ((row)->documentation = str((item), "documentation"),                                       \
      (row)->minArgumentCount = arity((item), "min_argument_count", (row)->parameterCount),      \
      (row)->maxArgumentCount = arity((item), "max_argument_count", (row)->parameterCount), 1))

static int functions(ZrLspHostCatalog *c, const cJSON *array, ZrLibModuleDescriptor *m) {
    const cJSON *item;
    ZrLibFunctionDescriptor *rows = table(c, length(array), sizeof(*rows));
    m->functions = rows;
    if (!rows)
        return 0;
    cJSON_ArrayForEach(item, array) {
        ZrLibFunctionDescriptor *row = rows + m->functionCount++;
        row->name = str(item, "name");
        row->returnTypeName = type(item, "return_type");
        if (!row->name || !row->returnTypeName || !cJSON_IsArray(field(item, "parameters")) || !CALLABLE(c, row, item))
            return 0;
    }
    return 1;
}

/* Integers and non-finite floats are strings, because JSON numbers cannot hold them exactly. */
typedef struct HostValue {
    EZrLibConstantKind kind;
    TZrInt64 intValue;
    TZrFloat64 floatValue;
    const char *stringValue;
    TZrBool boolValue;
} HostValue;
static HostValue literal(const cJSON *item) {
    static const char *const kinds[] = {"null", "bool", "int", "float", "string", "array"};
    const cJSON *value = field(item, "value");
    const char *text = cJSON_GetStringValue(value);
    int kind = find(kinds, COUNT(kinds), str(item, "value_kind"));
    HostValue out = {kind < 0 ? ZR_LIB_CONSTANT_KIND_NULL : (EZrLibConstantKind)kind, 0, 0, NULL, ZR_FALSE};
    if (out.kind == ZR_LIB_CONSTANT_KIND_BOOL)
        out.boolValue = cJSON_IsTrue(value) ? ZR_TRUE : ZR_FALSE;
    else if (out.kind == ZR_LIB_CONSTANT_KIND_INT)
        out.intValue = text ? strtoll(text, NULL, 10) : cJSON_IsNumber(value) ? (TZrInt64)value->valueint : 0;
    else if (out.kind == ZR_LIB_CONSTANT_KIND_FLOAT)
        out.floatValue = text ? (!strcmp(text, "inf") ? INFINITY : !strcmp(text, "-inf") ? -INFINITY : NAN)
                              : cJSON_IsNumber(value) ? value->valuedouble : 0;
    else if (out.kind == ZR_LIB_CONSTANT_KIND_STRING)
        out.stringValue = text;
    return out;
}
#define SET_LITERAL(row, item)                     \
    do {                                           \
        HostValue value_ = literal(item);          \
        (row)->kind = value_.kind;                 \
        (row)->intValue = value_.intValue;         \
        (row)->floatValue = value_.floatValue;     \
        (row)->stringValue = value_.stringValue;   \
        (row)->boolValue = value_.boolValue;       \
    } while (0)

static int constants(ZrLspHostCatalog *c, const cJSON *array, ZrLibModuleDescriptor *m) {
    const cJSON *item;
    ZrLibConstantDescriptor *rows = table(c, length(array), sizeof(*rows));
    m->constants = rows;
    if (!rows)
        return 0;
    EACH_NAMED(item, array) {
        ZrLibConstantDescriptor *row = rows + m->constantCount++;
        row->name = str(item, "name");
        row->documentation = str(item, "documentation");
        row->typeName = type_or_any(item, "type_ref");
        SET_LITERAL(row, item);
    }
    return 1;
}

static int links(ZrLspHostCatalog *c, const cJSON *array, ZrLibModuleDescriptor *m, size_t spare) {
    const cJSON *item;
    ZrLibModuleLinkDescriptor *rows = table(c, length(array) + spare, sizeof(*rows));
    m->moduleLinks = rows;
    if (!rows)
        return 0;
    EACH_NAMED(item, array) {
        const char *target = str(item, "module_name");
        if (target && *target)
            rows[m->moduleLinkCount++] = (ZrLibModuleLinkDescriptor){
                    str(item, "name"), target, str(item, "documentation")};
    }
    return 1;
}

static int fields(ZrLspHostCatalog *c, const cJSON *array, ZrLibTypeDescriptor *t) {
    const cJSON *item;
    ZrLibFieldDescriptor *rows = table(c, length(array), sizeof(*rows));
    t->fields = rows;
    if (!rows)
        return 0;
    EACH_NAMED(item, array) {
        ZrLibFieldDescriptor *row = rows + t->fieldCount++;
        row->name = str(item, "name");
        row->typeName = type_or_any(item, "type_ref");
        row->documentation = str(item, "documentation");
        row->isReadonly = flag(item, "is_readonly");
        row->runtimeOnly = flag(item, "is_runtime_only");
    }
    return 1;
}

static TZrUInt32 receiver_flags(const cJSON *item) {
    return flag(item, "is_readonly_receiver") ? (TZrUInt32)ZR_LIB_NATIVE_DISPATCH_FLAG_READONLY_RECEIVER : 0u;
}

static int methods(ZrLspHostCatalog *c, const cJSON *array, ZrLibTypeDescriptor *t) {
    static const char *const access[] = {NULL, "writable", "readonly"};
    const cJSON *item;
    ZrLibMethodDescriptor *rows = table(c, length(array), sizeof(*rows));
    t->methods = rows;
    if (!rows)
        return 0;
    EACH_NAMED(item, array) {
        ZrLibMethodDescriptor *row = rows + t->methodCount++;
        int reference = find(access, COUNT(access), str(item, "property_reference_access"));
        row->name = str(item, "name");
        row->returnTypeName = type_or_any(item, "return_type");
        row->isStatic = flag(item, "is_static");
        row->dispatchFlags = receiver_flags(item);
        row->propertyName = str(item, "property_name");
        row->propertyReferenceAccess = reference > 0 ? (EZrLibReferenceAccess)reference : ZR_LIB_REFERENCE_ACCESS_NONE;
        row->propertyExportsWritableRef = flag(item, "property_exports_writable_ref");
        if (!CALLABLE(c, row, item))
            return 0;
    }
    return 1;
}

static int meta_methods(ZrLspHostCatalog *c, const cJSON *array, ZrLibTypeDescriptor *t) {
    const cJSON *item;
    ZrLibMetaMethodDescriptor *rows = table(c, length(array), sizeof(*rows));
    t->metaMethods = rows;
    if (!rows)
        return 0;
    EACH_NAMED(item, array) {
        int meta = find((const char *const *)CZrMetaName, ZR_META_ENUM_MAX, str(item, "name"));
        if (meta < 0)
            continue;
        ZrLibMetaMethodDescriptor *row = rows + t->metaMethodCount++;
        row->metaType = (EZrMetaType)meta;
        row->returnTypeName = type_or_any(item, "return_type");
        row->dispatchFlags = receiver_flags(item);
        if (!CALLABLE(c, row, item))
            return 0;
    }
    return 1;
}

static int enum_members(ZrLspHostCatalog *c, const cJSON *array, ZrLibTypeDescriptor *t) {
    const cJSON *item;
    ZrLibEnumMemberDescriptor *rows = table(c, length(array), sizeof(*rows));
    t->enumMembers = rows;
    if (!rows)
        return 0;
    EACH_NAMED(item, array) {
        ZrLibEnumMemberDescriptor *row = rows + t->enumMemberCount++;
        row->name = str(item, "name");
        row->documentation = str(item, "documentation");
        SET_LITERAL(row, item);
    }
    return 1;
}

static EZrObjectPrototypeType prototype(const char *kind) {
    static const struct {
        const char *name;
        EZrObjectPrototypeType type;
    } kinds[] = {
            {"class", ZR_OBJECT_PROTOTYPE_TYPE_CLASS},   {"interface", ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE},
            {"struct", ZR_OBJECT_PROTOTYPE_TYPE_STRUCT}, {"enum", ZR_OBJECT_PROTOTYPE_TYPE_ENUM},
            {"union", ZR_OBJECT_PROTOTYPE_TYPE_UNION},   {"module", ZR_OBJECT_PROTOTYPE_TYPE_MODULE},
    };
    for (size_t i = 0; kind && i < COUNT(kinds); ++i)
        if (!strcmp(kind, kinds[i].name))
            return kinds[i].type;
    return ZR_OBJECT_PROTOTYPE_TYPE_NATIVE;
}

static int types(ZrLspHostCatalog *c, const cJSON *array, ZrLibModuleDescriptor *m) {
    const cJSON *item;
    ZrLibTypeDescriptor *rows = table(c, length(array), sizeof(*rows));
    m->types = rows;
    if (!rows)
        return 0;
    cJSON_ArrayForEach(item, array) {
        ZrLibTypeDescriptor *row = rows + m->typeCount++;
        row->name = str(item, "name");
        if (!row->name)
            return 0;
        row->documentation = str(item, "documentation");
        row->prototypeType = prototype(str(item, "prototype_kind"));
        row->extendsTypeName = str(item, "extends");
        row->enumValueTypeName = str(item, "enum_value_type");
        row->constructorSignature = str(item, "constructor_signature");
        /* Older publications say nothing about construction. Do not report it as an error for them. */
        TZrBool constructible = row->prototypeType != ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE &&
                                row->prototypeType != ZR_OBJECT_PROTOTYPE_TYPE_MODULE;
        row->allowValueConstruction = field(item, "allow_value_construction")
                                              ? flag(item, "allow_value_construction") : constructible;
        row->allowBoxedConstruction = field(item, "allow_boxed_construction")
                                              ? flag(item, "allow_boxed_construction") : constructible;
        if (!strings(c, field(item, "implements"), &row->implementsTypeNames, &row->implementsTypeCount) ||
            !generics(c, item, &row->genericParameters, &row->genericParameterCount) ||
            !fields(c, field(item, "fields"), row) || !methods(c, field(item, "methods"), row) ||
            !meta_methods(c, field(item, "meta_methods"), row) ||
            !enum_members(c, field(item, "enum_members"), row))
            return 0;
    }
    return 1;
}

static int module_rows(ZrLspHostCatalog *c, ZrLibModuleDescriptor *m, const cJSON *o, size_t spareLinks) {
    const cJSON *f = field(o, "functions"), *t = field(o, "types");
    m->documentation = str(o, "documentation");
    m->moduleVersion = str(o, "version");
    return cJSON_IsArray(f) && cJSON_IsArray(t) && links(c, field(o, "module_links"), m, spareLinks) &&
           constants(c, field(o, "constants"), m) && functions(c, f, m) && types(c, t, m);
}

/* The name after "zircon." when it is one segment, which ZE publishes as a category of its root. */
static const char *zircon_category(const char *name) {
    const char *category = !strncmp(name, ZIRCON ".", sizeof(ZIRCON)) ? name + sizeof(ZIRCON) : NULL;
    return category && *category && !strchr(category, '.') ? category : NULL;
}
/* The language server has its own zr.* contracts. A host cannot replace them. */
static int official(const char *name) { return !strcmp(name, "zr") || !strncmp(name, "zr.", 3); }

/* ZE does not have to publish a root or its links: "zircon" always lists the published categories. */
static int zircon_root(ZrLspHostCatalog *c, const cJSON *rows) {
    size_t categories = 0;
    int published = 0;
    const cJSON *row;
    cJSON_ArrayForEach(row, rows) {
        const char *name = str(field(row, "module"), "name");
        published |= name && !strcmp(name, ZIRCON);
        categories += name && zircon_category(name);
    }
    ZrLibModuleDescriptor *root = (ZrLibModuleDescriptor *)ZrLspHostCatalog_Find(c, ZIRCON);
    if (!published && (categories || !c->count)) {
        c->empty = !categories;
        root = c->modules + c->count++;
        root->moduleName = ZIRCON;
        root->isContractOnly = ZR_TRUE;
        if (!links(c, NULL, root, categories))
            return 0;
    }
    if (!root)
        return 1;
    ZrLibModuleLinkDescriptor *all = (ZrLibModuleLinkDescriptor *)root->moduleLinks;
    for (size_t i = 0; i < c->count; ++i) {
        const ZrLibModuleDescriptor *m = c->modules + i;
        const char *category = zircon_category(m->moduleName);
        TZrSize j = 0;
        while (category && j < root->moduleLinkCount && strcmp(all[j].name, category) != 0)
            ++j;
        if (category && j == root->moduleLinkCount)
            all[root->moduleLinkCount++] = (ZrLibModuleLinkDescriptor){category, m->moduleName, m->documentation};
    }
    return 1;
}

ZrLspHostCatalog *ZrLspHostCatalog_Parse(char *bytes) {
    if (!bytes)
        return NULL;
    /* Live and saved publications need the same content identity. The project
     * URI and provider generation are carried separately by the LSP. */
    TZrUInt64 revision = ZrCore_Artifact_HashBytes((const TZrByte *)bytes, strlen(bytes));
    cJSON *json = cJSON_Parse(bytes);
    free(bytes);
    cJSON *rows = field(json, "modules"), *version = field(json, "schema_version"), *row;
    ZrLspHostCatalog *c = cJSON_IsArray(rows) && cJSON_IsNumber(version) && version->valuedouble == 1
                                  ? calloc(1, sizeof(*c)) : NULL;
    if (!c) {
        cJSON_Delete(json);
        return NULL;
    }
    snprintf(c->origin, sizeof(c->origin), ZR_LSP_HOST_CATALOG_ORIGIN_PREFIX "%016llx",
             (unsigned long long)revision);
    c->json = json;
    c->modules = table(c, length(rows) + 1, sizeof(*c->modules));
    if (!c->modules)
        goto fail;
    cJSON_ArrayForEach(row, rows) {
        const cJSON *module = field(row, "module");
        const char *name = str(module, "name");
        if (!name || !*name || ZrLspHostCatalog_Find(c, name))
            goto fail;
        if (official(name))
            continue;
        ZrLibModuleDescriptor *m = c->modules + c->count++;
        m->moduleName = name;
        m->isContractOnly = ZR_TRUE;
        if (!module_rows(c, m, module, !strcmp(name, ZIRCON) ? length(rows) : 0))
            goto fail;
    }
    if (zircon_root(c, rows))
        return c;
fail:
    ZrLspHostCatalog_Free(c);
    return NULL;
}

void ZrLspHostCatalog_Free(ZrLspHostCatalog *c) {
    if (!c)
        return;
    while (c->blocks) {
        HostBlock *next = c->blocks->next;
        free(c->blocks);
        c->blocks = next;
    }
    cJSON_Delete(c->json);
    free(c);
}
const char *ZrLspHostCatalog_Origin(const ZrLspHostCatalog *catalog) {
    return catalog ? catalog->origin : NULL;
}
ZrLibContractModules ZrLspHostCatalog_Modules(const ZrLspHostCatalog *c) {
    return (ZrLibContractModules){c ? c->modules : NULL, c ? c->count : 0u};
}
const ZrLibModuleDescriptor *ZrLspHostCatalog_At(const ZrLspHostCatalog *c, TZrSize index) {
    return c && !c->empty && index < c->count ? c->modules + index : NULL;
}
const ZrLibModuleDescriptor *ZrLspHostCatalog_Find(const ZrLspHostCatalog *c, const char *name) {
    for (size_t i = 0; c && name && i < c->count; i++)
        if (strcmp(c->modules[i].moduleName, name) == 0)
            return c->modules + i;
    return NULL;
}
