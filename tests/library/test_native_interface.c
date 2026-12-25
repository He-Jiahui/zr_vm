#include "unity.h"

#include "path_support.h"
#include "runtime_support.h"
#include "cJSON/cJSON.h"
#include "zr_vm_library/file.h"
#include "zr_vm_library/native_interface.h"

#include <stdlib.h>
#include <string.h>

#define COUNT(ARRAY) (sizeof(ARRAY) / sizeof((ARRAY)[0]))

static const TZrChar *const k_ordered[] = {"IOrdered"};
static const ZrLibGenericParameterDescriptor k_item[] = {{"T", "Element type.", k_ordered, 1U}};
static const ZrLibParameterDescriptor k_move[] = {
        {"dx", "float", "Offset.", ZR_LIB_PARAMETER_PASSING_MODE_VALUE},
        {"hit", "bool", ZR_NULL, ZR_LIB_PARAMETER_PASSING_MODE_OUT}};
static const ZrLibFieldDescriptor k_entity_fields[] = {
        {"position", "Vec2", "World position.", 0U, ZR_FALSE, ZR_TRUE},
        {"tag", ZR_NULL, ZR_NULL, 0U, ZR_FALSE, ZR_FALSE}};
static const ZrLibMethodDescriptor k_entity_methods[] = {
        {.name = "move", .minArgumentCount = 2U, .maxArgumentCount = 2U, .returnTypeName = "Entity",
         .documentation = "Move the entity.", .parameters = k_move, .parameterCount = COUNT(k_move),
         .dispatchFlags = ZR_LIB_NATIVE_DISPATCH_FLAG_READONLY_RECEIVER},
        {.name = "spawn", .maxArgumentCount = 3U, .returnTypeName = "Entity", .isStatic = ZR_TRUE},
        {.name = "__get_speed", .returnTypeName = "float", .propertyName = "speed",
         .propertyReferenceAccess = ZR_LIB_REFERENCE_ACCESS_READONLY}};
static const ZrLibMetaMethodDescriptor k_entity_meta[] = {
        {.metaType = ZR_META_CONSTRUCTOR, .returnTypeName = "Entity"}};
static const ZrLibEnumMemberDescriptor k_layers[] = {
        {.name = "Ground", .kind = ZR_LIB_CONSTANT_KIND_INT, .intValue = 1},
        {.name = "Last", .kind = ZR_LIB_CONSTANT_KIND_INT, .intValue = INT64_MAX, .documentation = "Sentinel."}};
static const TZrChar *const k_implements[] = {"IOrdered"};
static const ZrLibTypeDescriptor k_types[] = {
        {.name = "IOrdered", .prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_INTERFACE},
        {.name = "Vec2", .prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_STRUCT, .allowValueConstruction = ZR_TRUE},
        {.name = "Entity", .prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_CLASS, .fields = k_entity_fields,
         .fieldCount = COUNT(k_entity_fields), .methods = k_entity_methods, .methodCount = COUNT(k_entity_methods),
         .metaMethods = k_entity_meta, .metaMethodCount = 1U, .documentation = "A placed object.",
         .extendsTypeName = "Node", .implementsTypeNames = k_implements, .implementsTypeCount = 1U,
         .allowBoxedConstruction = ZR_TRUE, .constructorSignature = "Entity()", .genericParameters = k_item,
         .genericParameterCount = 1U},
        {.name = "Layer", .prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_ENUM, .enumMembers = k_layers,
         .enumMemberCount = COUNT(k_layers), .enumValueTypeName = "int"}};
static const ZrLibFunctionDescriptor k_functions[] = {
        {.name = "find", .minArgumentCount = 2U, .maxArgumentCount = 2U, .returnTypeName = "Entity",
         .documentation = "Find \"one\".", .parameters = k_move, .parameterCount = COUNT(k_move)}};
static const ZrLibConstantDescriptor k_constants[] = {
        {.name = "GRAVITY", .kind = ZR_LIB_CONSTANT_KIND_FLOAT, .floatValue = 9.5},
        {.name = "ORIGIN", .kind = ZR_LIB_CONSTANT_KIND_NULL, .typeName = "Vec2"}};
static const ZrLibModuleLinkDescriptor k_links[] = {{"audio", "game.audio.mixer", ZR_NULL}};

static ZrLibModuleDescriptor world_module(void) {
    return (ZrLibModuleDescriptor){.abiVersion = ZR_VM_NATIVE_PLUGIN_ABI_VERSION, .moduleName = "game.world",
            .constants = k_constants, .constantCount = COUNT(k_constants), .functions = k_functions,
            .functionCount = COUNT(k_functions), .types = k_types, .typeCount = COUNT(k_types),
            .documentation = "World access.", .moduleLinks = k_links, .moduleLinkCount = 1U, .moduleVersion = "2.1.0",
            .minRuntimeAbi = ZR_VM_NATIVE_RUNTIME_ABI_VERSION};
}

void setUp(void) {}
void tearDown(void) {}

static const cJSON *get(const cJSON *object, const char *key) {
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(object, key);
    TEST_ASSERT_NOT_NULL_MESSAGE(value, key);
    return value;
}

static const cJSON *named(const cJSON *rows, const char *name) {
    const cJSON *row;
    cJSON_ArrayForEach(row, rows) {
        if (strcmp(get(row, "name")->valuestring, name) == 0) {
            return row;
        }
    }
    TEST_FAIL_MESSAGE(name);
    return ZR_NULL;
}

static void expect_text(const cJSON *object, const char *key, const char *expected) {
    TEST_ASSERT_EQUAL_STRING(expected, cJSON_GetStringValue(get(object, key)));
}

static void expect_type(const cJSON *object, const char *key, const char *expected) {
    expect_text(get(object, key), "type_name", expected);
}

static void test_modules_keep_member_types(void) {
    ZrLibModuleDescriptor world = world_module();
    const ZrLibModuleDescriptor *modules[] = {&world};
    TZrChar *text = ZrLibrary_NativeInterface_SerializeModules(modules, 1U);
    cJSON *document;
    const cJSON *module, *entity, *method, *parameter, *layer;

    TEST_ASSERT_NOT_NULL(text);
    document = cJSON_Parse(text);
    ZrLibrary_NativeInterface_FreeText(text);
    TEST_ASSERT_NOT_NULL(document);
    TEST_ASSERT_EQUAL_INT(1, get(document, "schema_version")->valueint);
    TEST_ASSERT_EQUAL_INT(1, cJSON_GetArraySize(get(document, "modules")));
    module = get(cJSON_GetArrayItem(get(document, "modules"), 0), "module");
    expect_text(module, "name", "game.world");
    expect_text(module, "version", "2.1.0");
    expect_text(module, "documentation", "World access.");
    expect_text(named(get(module, "module_links"), "audio"), "module_name", "game.audio.mixer");
    expect_type(named(get(module, "constants"), "GRAVITY"), "type_ref", "float");
    TEST_ASSERT_EQUAL_DOUBLE(9.5, get(named(get(module, "constants"), "GRAVITY"), "value")->valuedouble);
    expect_type(named(get(module, "constants"), "ORIGIN"), "type_ref", "Vec2");
    expect_text(named(get(module, "functions"), "find"), "documentation", "Find \"one\".");
    expect_type(named(get(module, "functions"), "find"), "return_type", "Entity");

    entity = named(get(module, "types"), "Entity");
    expect_text(entity, "prototype_kind", "class");
    expect_text(entity, "extends", "Node");
    expect_text(entity, "constructor_signature", "Entity()");
    TEST_ASSERT_EQUAL_STRING("IOrdered", cJSON_GetArrayItem(get(entity, "implements"), 0)->valuestring);
    TEST_ASSERT_FALSE(cJSON_IsTrue(get(entity, "allow_value_construction")));
    TEST_ASSERT_TRUE(cJSON_IsTrue(get(entity, "allow_boxed_construction")));
    TEST_ASSERT_EQUAL_STRING(
            "IOrdered",
            cJSON_GetArrayItem(get(named(get(entity, "generic_parameters"), "T"), "constraints"), 0)->valuestring);
    expect_type(named(get(entity, "fields"), "position"), "type_ref", "Vec2");
    TEST_ASSERT_TRUE(cJSON_IsTrue(get(named(get(entity, "fields"), "position"), "is_readonly")));
    /* An undeclared type stays visible as unknown, not as an empty name. */
    expect_type(named(get(entity, "fields"), "tag"), "type_ref", "any");
    TEST_ASSERT_NULL(cJSON_GetObjectItemCaseSensitive(named(get(entity, "fields"), "tag"), "is_readonly"));

    method = named(get(entity, "methods"), "move");
    expect_type(method, "return_type", "Entity");
    TEST_ASSERT_TRUE(cJSON_IsTrue(get(method, "is_readonly_receiver")));
    parameter = named(get(method, "parameters"), "hit");
    expect_type(parameter, "type_ref", "bool");
    expect_text(parameter, "passing_mode", "out");
    /* Arity without parameter rows is not the same as "no arguments". */
    method = named(get(entity, "methods"), "spawn");
    TEST_ASSERT_TRUE(cJSON_IsTrue(get(method, "is_static")));
    TEST_ASSERT_EQUAL_INT(3, get(method, "max_argument_count")->valueint);
    TEST_ASSERT_EQUAL_INT(0, cJSON_GetArraySize(get(method, "parameters")));
    method = named(get(entity, "methods"), "__get_speed");
    expect_text(method, "property_name", "speed");
    expect_text(method, "property_reference_access", "readonly");
    expect_type(named(get(entity, "meta_methods"), "CONSTRUCTOR"), "return_type", "Entity");

    layer = named(get(module, "types"), "Layer");
    expect_text(layer, "prototype_kind", "enum");
    expect_text(layer, "enum_value_type", "int");
    /* The largest int survives only as text. */
    expect_text(named(get(layer, "enum_members"), "Last"), "value", "9223372036854775807");
    expect_text(named(get(module, "types"), "IOrdered"), "prototype_kind", "interface");
    expect_text(named(get(module, "types"), "Vec2"), "prototype_kind", "struct");
    cJSON_Delete(document);
}

static void test_registry_omits_official_modules(void) {
    static const ZrLibModuleDescriptor audio = {.abiVersion = ZR_VM_NATIVE_PLUGIN_ABI_VERSION,
            .moduleName = "game.audio.mixer", .minRuntimeAbi = ZR_VM_NATIVE_RUNTIME_ABI_VERSION};
    ZrLibModuleDescriptor world = world_module();
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    TZrChar *text;
    cJSON *document;
    const cJSON *rows;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_Attach(state->global));
    TEST_ASSERT_NOT_NULL(ZrLibrary_NativeRegistry_FindModule(state->global, "zr.builtin"));
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_RegisterModule(state->global, &world));
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_RegisterModule(state->global, &audio));
    text = ZrLibrary_NativeInterface_SerializeRegistry(state->global);
    TEST_ASSERT_NOT_NULL(text);
    document = cJSON_Parse(text);
    ZrLibrary_NativeInterface_FreeText(text);
    rows = get(document, "modules");
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(rows));
    expect_text(get(cJSON_GetArrayItem(rows, 0), "module"), "name", "game.world");
    expect_text(get(cJSON_GetArrayItem(rows, 1), "module"), "name", "game.audio.mixer");
    cJSON_Delete(document);
    ZrTests_Runtime_State_Destroy(state);
}

static void test_invalid_modules_publish_nothing(void) {
    ZrLibModuleDescriptor world = world_module(), unnamed = world_module();
    const ZrLibModuleDescriptor *duplicate[] = {&world, &world};
    const ZrLibModuleDescriptor *missing[] = {&world, &unnamed};
    const ZrLibFieldDescriptor field = {.typeName = "int"};
    const ZrLibTypeDescriptor type = {.name = "Broken", .fields = &field, .fieldCount = 1U};
    TZrChar *text;

    unnamed.moduleName = ZR_NULL;
    TEST_ASSERT_NULL(ZrLibrary_NativeInterface_SerializeModules(duplicate, 2U));
    TEST_ASSERT_NULL(ZrLibrary_NativeInterface_SerializeModules(missing, 2U));
    TEST_ASSERT_NULL(ZrLibrary_NativeInterface_SerializeModules(ZR_NULL, 1U));
    TEST_ASSERT_NULL(ZrLibrary_NativeInterface_SerializeRegistry(ZR_NULL));
    world.types = &type;
    world.typeCount = 1U;
    TEST_ASSERT_NULL(ZrLibrary_NativeInterface_SerializeModules(duplicate, 1U));
    ZrLibrary_NativeInterface_FreeText(ZR_NULL);
    text = ZrLibrary_NativeInterface_SerializeModules(ZR_NULL, 0U);
    TEST_ASSERT_EQUAL_STRING("{\"schema_version\":1,\"modules\":[]}", text);
    ZrLibrary_NativeInterface_FreeText(text);
}

static void expect_file(const TZrChar *path, const TZrChar *expected) {
    TZrBytePtr bytes = ZR_NULL;
    TZrSize length = 0U;

    TEST_ASSERT_TRUE(ZrTests_ReadFileBytes(path, &bytes, &length));
    TEST_ASSERT_EQUAL_UINT64(strlen(expected), length);
    TEST_ASSERT_EQUAL_MEMORY(expected, bytes, length);
    free(bytes);
}

static void test_file_is_replaced_whole(void) {
    TZrChar path[ZR_TESTS_PATH_MAX], directory[ZR_LIBRARY_MAX_PATH_LENGTH], blocked[ZR_TESTS_PATH_MAX + 32];
    SZrLibrary_File_List entries = {0};

    TEST_ASSERT_TRUE(ZrTests_Path_GetGeneratedArtifact(
            "native_interface", "publication", "interfaces", ".json", path, sizeof(path)));
    TEST_ASSERT_TRUE(ZrLibrary_File_GetDirectory(path, directory));
    if (ZrLibrary_File_Exist(directory) != ZR_LIBRARY_FILE_NOT_EXIST) {
        TEST_ASSERT_TRUE(ZrLibrary_File_Delete(directory, ZR_TRUE));
    }
    TEST_ASSERT_TRUE(ZrLibrary_NativeInterface_WriteFile(path, "a longer first description"));
    TEST_ASSERT_TRUE(ZrLibrary_NativeInterface_WriteFile(path, "second"));
    expect_file(path, "second");
    /* A file cannot serve as the parent directory. The failed write leaves no trace. */
    snprintf(blocked, sizeof(blocked), "%s/child.json", path);
    TEST_ASSERT_FALSE(ZrLibrary_NativeInterface_WriteFile(blocked, "third"));
    TEST_ASSERT_FALSE(ZrLibrary_NativeInterface_WriteFile(directory, "third"));
    TEST_ASSERT_FALSE(ZrLibrary_NativeInterface_WriteFile(path, ZR_NULL));
    TEST_ASSERT_FALSE(ZrLibrary_NativeInterface_WriteFile("", "third"));
    expect_file(path, "second");
    TEST_ASSERT_TRUE(ZrLibrary_File_ListDirectory(directory, ZR_FALSE, &entries));
    TEST_ASSERT_EQUAL_UINT64(1U, entries.count);
    ZrLibrary_File_List_Free(&entries);
}

static void test_contract_modules_hide_registered_ones_until_restored(void) {
    SZrState *state = ZrTests_Runtime_State_Create(ZR_NULL);
    ZrLibModuleDescriptor registered = world_module();
    ZrLibModuleDescriptor described[2] = {world_module(), world_module()};
    ZrLibContractModules view = {described, 2U};
    ZrLibContractModules previous;
    TZrSize count;

    TEST_ASSERT_NOT_NULL(state);
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_Attach(state->global));
    TEST_ASSERT_TRUE(ZrLibrary_NativeRegistry_RegisterModule(state->global, &registered));
    count = ZrLibrary_NativeRegistry_GetModuleCount(state->global);
    described[0].isContractOnly = ZR_TRUE;
    /* The second one claims to be executable, which a description from another process never is. */
    described[1].moduleName = "game.executable";

    previous = ZrLibrary_NativeRegistry_SetContractModules(state->global, view);
    TEST_ASSERT_EQUAL_UINT64(0U, previous.count);
    TEST_ASSERT_EQUAL_PTR(&described[0], ZrLibrary_NativeRegistry_FindModule(state->global, "game.world"));
    TEST_ASSERT_NULL(ZrLibrary_NativeRegistry_FindModule(state->global, "game.executable"));
    TEST_ASSERT_EQUAL_UINT64(count, ZrLibrary_NativeRegistry_GetModuleCount(state->global));

    view = ZrLibrary_NativeRegistry_SetContractModules(state->global, previous);
    TEST_ASSERT_EQUAL_PTR(described, view.modules);
    TEST_ASSERT_EQUAL_PTR(&registered, ZrLibrary_NativeRegistry_FindModule(state->global, "game.world"));
    ZrTests_Runtime_State_Destroy(state);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_modules_keep_member_types);
    RUN_TEST(test_registry_omits_official_modules);
    RUN_TEST(test_invalid_modules_publish_nothing);
    RUN_TEST(test_file_is_replaced_whole);
    RUN_TEST(test_contract_modules_hide_registered_ones_until_restored);
    return UNITY_END();
}
