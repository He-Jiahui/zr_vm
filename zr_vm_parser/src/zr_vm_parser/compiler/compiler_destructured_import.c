#include "compiler/compiler_destructured_import.h"

#include <stdio.h>
#include <string.h>

#include "compiler/compiler_import_type_alias.h"
#include "compiler/compiler_internal.h"
#include "compiler/expression/compile_expression_internal.h"
#include "type_inference/type_inference_internal.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/string.h"

typedef struct SZrDestructuredFunction {
    TZrSymbolId symbolId;
    SZrString *moduleVariable;
    SZrString *functionName;
} SZrDestructuredFunction;

typedef struct SZrSyntheticNodes {
    SZrAstNode *nodes;
    TZrSize count;
} SZrSyntheticNodes;

/* `module.name`, followed by the members of the original expression. */
typedef struct SZrDestructuredCall {
    const SZrAstNode *origin;
    SZrAstNode *call;
} SZrDestructuredCall;

static SZrAstNode *synthetic_nodes_new(SZrCompilerState *cs, TZrSize count) {
    SZrSyntheticNodes block;

    block.count = count;
    block.nodes = ZrCore_Memory_RawMallocWithType(cs->state->global, sizeof(SZrAstNode) * count,
                                                  ZR_MEMORY_NATIVE_TYPE_ARRAY);
    if (block.nodes == ZR_NULL) {
        return ZR_NULL;
    }
    memset(block.nodes, 0, sizeof(SZrAstNode) * count);
    ZrCore_Array_Push(cs->state, &cs->syntheticNodes, &block);
    return block.nodes;
}

static void synthetic_identifier_init(SZrAstNode *node, SZrString *name, SZrFileRange location) {
    node->type = ZR_AST_IDENTIFIER_LITERAL;
    node->location = location;
    node->data.identifier.name = name;
    node->data.identifier.syntaxContext = ZrParser_SyntaxContext_Root();
}

static SZrAstNode *synthetic_module_member(SZrCompilerState *cs, SZrString *moduleVariable, SZrString *memberName,
                                           const SZrAstNodeArray *followers, const SZrAstNode *origin) {
    const TZrSize followerCount = followers != ZR_NULL ? followers->count : 0u;
    SZrAstNode *nodes = synthetic_nodes_new(cs, 4u);
    SZrAstNodeArray *members;

    if (nodes == ZR_NULL) {
        return ZR_NULL;
    }
    members = ZrParser_AstNodeArray_New(cs->state, followerCount + 1u);
    if (members == ZR_NULL) {
        return ZR_NULL;
    }
    nodes[0].type = ZR_AST_PRIMARY_EXPRESSION;
    nodes[0].location = origin->location;
    nodes[0].data.primaryExpression.property = &nodes[1];
    nodes[0].data.primaryExpression.members = members;
    synthetic_identifier_init(&nodes[1], moduleVariable, origin->location);
    nodes[2].type = ZR_AST_MEMBER_EXPRESSION;
    nodes[2].location = origin->location;
    nodes[2].data.memberExpression.property = &nodes[3];
    synthetic_identifier_init(&nodes[3], memberName, origin->location);
    members->nodes[0] = &nodes[2];
    for (TZrSize index = 0u; index < followerCount; index++) {
        members->nodes[index + 1u] = followers->nodes[index];
    }
    members->count = followerCount + 1u;
    return nodes;
}

/* `source.name`, or `source[index]` when there is no name. */
static SZrAstNode *synthetic_element(SZrCompilerState *cs, SZrAstNode *source, SZrString *name, TZrSize index,
                                     SZrFileRange location) {
    SZrAstNode *nodes = synthetic_nodes_new(cs, 3u);
    SZrAstNodeArray *members = nodes != ZR_NULL ? ZrParser_AstNodeArray_New(cs->state, 1u) : ZR_NULL;

    if (members == ZR_NULL) {
        return ZR_NULL;
    }
    nodes[0].type = ZR_AST_PRIMARY_EXPRESSION;
    nodes[0].location = location;
    nodes[0].data.primaryExpression.property = source;
    nodes[0].data.primaryExpression.members = members;
    nodes[1].type = ZR_AST_MEMBER_EXPRESSION;
    nodes[1].location = location;
    nodes[1].data.memberExpression.property = &nodes[2];
    nodes[1].data.memberExpression.computed = (TZrBool)(name == ZR_NULL);
    if (name != ZR_NULL) {
        synthetic_identifier_init(&nodes[2], name, location);
    } else {
        nodes[2].type = ZR_AST_INTEGER_LITERAL;
        nodes[2].location = location;
        nodes[2].data.integerLiteral.value = (TZrInt64)index;
    }
    members->nodes[0] = &nodes[1];
    members->count = 1u;
    return nodes;
}

TZrBool compiler_module_exports_function(SZrCompilerState *cs, SZrString *moduleName, SZrString *name) {
    const SZrTypePrototypeInfo *module = moduleName != ZR_NULL ? find_compiler_type_prototype(cs, moduleName) : ZR_NULL;
    const SZrTypeMemberInfo *member;

    if (module == ZR_NULL || module->type != ZR_OBJECT_PROTOTYPE_TYPE_MODULE || name == ZR_NULL) {
        return ZR_FALSE;
    }
    member = find_compiler_type_member(cs, moduleName, name);
    return (TZrBool)(member != ZR_NULL && member->memberType == ZR_AST_CLASS_METHOD && member->isStatic);
}

static TZrBool declare_variable(SZrCompilerState *cs, FZrDestructuredDeclare declare, const SZrIdentifier *name,
                                SZrFileRange location, const SZrType *typeInfo, SZrAstNode *value,
                                EZrAccessModifier accessModifier, TZrBool isConst) {
    SZrAstNode *nodes = value != ZR_NULL ? synthetic_nodes_new(cs, 2u) : ZR_NULL;

    if (nodes == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Failed to declare a destructured variable", location);
        return ZR_FALSE;
    }
    nodes[0].type = ZR_AST_VARIABLE_DECLARATION;
    nodes[0].location = location;
    nodes[0].data.variableDeclaration.pattern = &nodes[1];
    nodes[0].data.variableDeclaration.value = value;
    nodes[0].data.variableDeclaration.typeInfo = (SZrType *)typeInfo;
    nodes[0].data.variableDeclaration.accessModifier = accessModifier;
    nodes[0].data.variableDeclaration.isConst = isConst;
    nodes[1].type = ZR_AST_IDENTIFIER_LITERAL;
    nodes[1].location = location;
    nodes[1].data.identifier = *name;
    declare(cs, &nodes[0]);
    return (TZrBool)!cs->hasError;
}

/* A name that source code cannot spell. */
static SZrString *hidden_variable_name(SZrCompilerState *cs, const TZrChar *prefix, SZrFileRange location) {
    TZrChar buffer[ZR_PARSER_TYPE_NAME_BUFFER_LENGTH];
    const TZrInt32 length = snprintf(buffer, sizeof(buffer), "%s (%d:%d)", prefix,
                                     (int)location.start.line, (int)location.start.column);

    return length > 0 && (TZrSize)length < sizeof(buffer) ? ZrCore_String_Create(cs->state, buffer, (TZrSize)length)
                                                          : ZR_NULL;
}

TZrBool compiler_declare_destructured_functions(SZrCompilerState *cs, SZrAstNode *declaration) {
    const SZrVariableDeclaration *variable = &declaration->data.variableDeclaration;
    SZrString *moduleName = compiler_destructured_import_module(declaration);
    const SZrAstNodeArray *keys = moduleName != ZR_NULL ? variable->pattern->data.destructuringObject.keys : ZR_NULL;
    SZrIdentifier module;

    if (keys == ZR_NULL) {
        return ZR_TRUE;
    }
    memset(&module, 0, sizeof(module));
    module.syntaxContext = ZrParser_SyntaxContext_Root();
    for (TZrSize index = 0u; index < keys->count; index++) {
        SZrDestructuredFunction function;
        const SZrTypeBinding *binding;
        const SZrIdentifier *name;
        SZrFileRange location;

        if (!compiler_destructuring_entry(keys->nodes[index], &name, &function.functionName, &location) ||
            !compiler_module_exports_function(cs, moduleName, function.functionName)) {
            continue;
        }
        if (module.name == ZR_NULL) {
            module.name =
                    hidden_variable_name(cs, ZrCore_String_GetNativeString(moduleName), declaration->location);
            if (module.name == ZR_NULL ||
                !declare_variable(cs, ZrParser_Statement_Compile, &module, variable->value->location, ZR_NULL,
                                  variable->value, ZR_ACCESS_PRIVATE, ZR_TRUE)) {
                return ZR_FALSE;
            }
        }
        if (!declare_variable(cs, ZrParser_Statement_Compile, name, location, ZR_NULL,
                              synthetic_module_member(cs, module.name, function.functionName, ZR_NULL,
                                                      keys->nodes[index]),
                              ZR_ACCESS_PRIVATE, variable->isConst)) {
            return ZR_FALSE;
        }
        binding = cs->typeEnv != ZR_NULL ? ZrParser_TypeEnvironment_FindVariableBindingWithContext(
                                                   cs->typeEnv, name->name, name->syntaxContext)
                                         : ZR_NULL;
        if (variable->isConst && binding != ZR_NULL && binding->symbolId != ZR_SEMANTIC_ID_INVALID) {
            function.symbolId = binding->symbolId;
            function.moduleVariable = module.name;
            ZrCore_Array_Push(cs->state, &cs->destructuredFunctions, &function);
        }
    }
    return ZR_TRUE;
}

/* The variable at this place of the pattern. An array pattern has no field names. */
static const SZrIdentifier *pattern_variable(const SZrAstNode *pattern, TZrSize index, SZrString **outFieldName,
                                             SZrFileRange *outLocation) {
    const TZrBool isArray = (TZrBool)(pattern->type == ZR_AST_DESTRUCTURING_ARRAY);
    SZrAstNode *entry = isArray ? pattern->data.destructuringArray.keys->nodes[index]
                                : pattern->data.destructuringObject.keys->nodes[index];
    const SZrIdentifier *variable;

    if ((isArray && (entry == ZR_NULL || entry->type != ZR_AST_IDENTIFIER_LITERAL)) ||
        !compiler_destructuring_entry(entry, &variable, outFieldName, outLocation)) {
        return ZR_NULL;
    }
    if (isArray) {
        *outFieldName = ZR_NULL;
    } else if (entry->type == ZR_AST_KEY_VALUE_PAIR) {
        *outLocation = entry->data.keyValuePair.key->location;
    }
    return variable;
}

static TZrSize pattern_length(const SZrAstNode *pattern) {
    const SZrAstNodeArray *keys = pattern->type == ZR_AST_DESTRUCTURING_ARRAY ? pattern->data.destructuringArray.keys
                                                                              : pattern->data.destructuringObject.keys;

    return keys != ZR_NULL ? keys->count : 0u;
}

TZrBool compiler_is_destructuring_pattern(const SZrAstNode *pattern) {
    return (TZrBool)(pattern != ZR_NULL && (pattern->type == ZR_AST_DESTRUCTURING_OBJECT ||
                                            pattern->type == ZR_AST_DESTRUCTURING_ARRAY));
}

SZrAstNode *compiler_destructured_source(SZrCompilerState *cs, const SZrAstNode *pattern) {
    SZrString *name = hidden_variable_name(cs, "destructured", pattern->location);
    SZrAstNode *node = name != ZR_NULL ? synthetic_nodes_new(cs, 1u) : ZR_NULL;

    if (node == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "Failed to declare a destructured variable", pattern->location);
        return ZR_NULL;
    }
    synthetic_identifier_init(node, name, pattern->location);
    return node;
}

TZrBool compiler_declare_destructured_elements(SZrCompilerState *cs, FZrDestructuredDeclare declare,
                                               const SZrAstNode *pattern, SZrAstNode *source,
                                               EZrAccessModifier accessModifier, TZrBool isConst) {
    const TZrSize count = pattern_length(pattern);

    for (TZrSize index = 0u; index < count; index++) {
        SZrString *fieldName;
        SZrFileRange location;
        const SZrIdentifier *variable = pattern_variable(pattern, index, &fieldName, &location);

        if (variable != ZR_NULL &&
            !declare_variable(cs, declare, variable, location, ZR_NULL,
                              synthetic_element(cs, source, fieldName, index, location), accessModifier, isConst)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

/* A variable can be read directly, unless a name of the pattern hides it. */
static TZrBool pattern_can_read_directly(const SZrAstNode *pattern, const SZrAstNode *value) {
    const TZrSize count = pattern_length(pattern);

    if (value->type != ZR_AST_IDENTIFIER_LITERAL || value->data.identifier.name == ZR_NULL) {
        return ZR_FALSE;
    }
    for (TZrSize index = 0u; index < count; index++) {
        SZrString *fieldName;
        SZrFileRange location;
        const SZrIdentifier *variable = pattern_variable(pattern, index, &fieldName, &location);

        if (variable != ZR_NULL && ZrCore_String_Equal(variable->name, value->data.identifier.name)) {
            return ZR_FALSE;
        }
    }
    return ZR_TRUE;
}

TZrBool compiler_destructures_module(SZrCompilerState *cs, const SZrVariableDeclaration *declaration) {
    SZrInferredType type;
    TZrBool isModule;

    if (declaration->value == ZR_NULL || declaration->pattern->type != ZR_AST_DESTRUCTURING_OBJECT) {
        return ZR_FALSE;
    }
    if (declaration->value->type != ZR_AST_IDENTIFIER_LITERAL) {
        return (TZrBool)(declaration->value->type == ZR_AST_IMPORT_EXPRESSION);
    }
    ZrParser_InferredType_Init(cs->state, &type, ZR_VALUE_TYPE_OBJECT);
    isModule = (TZrBool)(ZrParser_ExpressionType_Infer(cs, declaration->value, &type) && type.typeName != ZR_NULL &&
                         type_name_is_module_prototype_inference(cs, type.typeName));
    ZrParser_InferredType_Free(cs->state, &type);
    return isModule;
}

TZrBool compiler_declare_destructured_values(SZrCompilerState *cs, FZrDestructuredDeclare declare,
                                             const SZrVariableDeclaration *declaration) {
    SZrAstNode *source = declaration->value;

    if (source == ZR_NULL) {
        ZrParser_Compiler_Error(cs, "A destructuring declaration needs a value", declaration->pattern->location);
        return ZR_FALSE;
    }
    if (declaration->typeInfo != ZR_NULL || !pattern_can_read_directly(declaration->pattern, source)) {
        source = compiler_destructured_source(cs, declaration->pattern);
        if (source == ZR_NULL ||
            !declare_variable(cs, declare, &source->data.identifier, declaration->value->location, declaration->typeInfo,
                              declaration->value, ZR_ACCESS_PRIVATE, ZR_TRUE)) {
            return ZR_FALSE;
        }
    }
    return compiler_declare_destructured_elements(cs, declare, declaration->pattern, source,
                                                  declaration->accessModifier, declaration->isConst);
}

static const SZrDestructuredFunction *find_destructured_function(SZrCompilerState *cs, const SZrIdentifier *name) {
    const SZrTypeBinding *binding =
            cs->destructuredFunctions.length != 0u && cs->typeEnv != ZR_NULL && name->name != ZR_NULL
                    ? ZrParser_TypeEnvironment_FindVariableBindingWithContext(cs->typeEnv, name->name,
                                                                              name->syntaxContext)
                    : ZR_NULL;

    if (binding == ZR_NULL || binding->symbolId == ZR_SEMANTIC_ID_INVALID) {
        return ZR_NULL;
    }
    for (TZrSize index = cs->destructuredFunctions.length; index > 0u; index--) {
        const SZrDestructuredFunction *function = ZrCore_Array_Get(&cs->destructuredFunctions, index - 1u);
        if (function->symbolId == binding->symbolId) {
            return function;
        }
    }
    return ZR_NULL;
}

SZrString *compiler_destructured_function_module(SZrCompilerState *cs, SZrString *name,
                                                 SZrSyntaxContext syntaxContext) {
    const SZrDestructuredFunction *function;
    SZrIdentifier identifier;

    memset(&identifier, 0, sizeof(identifier));
    identifier.name = name;
    identifier.syntaxContext = syntaxContext;
    function = find_destructured_function(cs, &identifier);
    return function != ZR_NULL ? function->moduleVariable : ZR_NULL;
}

TZrBool compiler_is_destructured_module_variable(SZrCompilerState *cs, SZrString *name) {
    for (TZrSize index = 0u; index < cs->destructuredFunctions.length; index++) {
        const SZrDestructuredFunction *function = ZrCore_Array_Get(&cs->destructuredFunctions, index);

        if (ZrCore_String_Equal(function->moduleVariable, name)) {
            return ZR_TRUE;
        }
    }
    return ZR_FALSE;
}

static TZrBool call_has_members(const SZrAstNode *call, const SZrAstNodeArray *members) {
    const SZrAstNodeArray *known = call->data.primaryExpression.members;

    return (TZrBool)(known->count == members->count + 1u &&
                     memcmp(known->nodes + 1, members->nodes, sizeof(*members->nodes) * members->count) == 0);
}

SZrAstNode *compiler_destructured_function_call(SZrCompilerState *cs, SZrAstNode *node) {
    const SZrPrimaryExpression *primary = &node->data.primaryExpression;
    const SZrDestructuredFunction *function;
    SZrDestructuredCall entry;

    if (primary->property == ZR_NULL || primary->property->type != ZR_AST_IDENTIFIER_LITERAL ||
        primary->members == ZR_NULL || primary->members->count == 0u || primary->members->nodes[0] == ZR_NULL ||
        primary->members->nodes[0]->type != ZR_AST_FUNCTION_CALL) {
        return node;
    }
    function = find_destructured_function(cs, &primary->property->data.identifier);
    if (function == ZR_NULL) {
        return node;
    }
    /* An expression is inferred several times in a row, so its call is near the end. */
    for (TZrSize index = cs->destructuredCalls.length; index > 0u; index--) {
        const SZrDestructuredCall *known = ZrCore_Array_Get(&cs->destructuredCalls, index - 1u);
        if (known->origin == node && call_has_members(known->call, primary->members)) {
            return known->call;
        }
    }
    entry.origin = node;
    entry.call = synthetic_module_member(cs, function->moduleVariable, function->functionName, primary->members,
                                         primary->property);
    if (entry.call == ZR_NULL) {
        return node;
    }
    entry.call->location = node->location;
    ZrCore_Array_Push(cs->state, &cs->destructuredCalls, &entry);
    return entry.call;
}

void compiler_free_destructured_imports(SZrCompilerState *cs) {
    for (TZrSize index = 0u; cs->syntheticNodes.isValid && index < cs->syntheticNodes.length; index++) {
        const SZrSyntheticNodes *block = ZrCore_Array_Get(&cs->syntheticNodes, index);

        if (block->nodes[0].type == ZR_AST_PRIMARY_EXPRESSION &&
            block->nodes[0].data.primaryExpression.members != ZR_NULL) {
            ZrParser_AstNodeArray_Free(cs->state, block->nodes[0].data.primaryExpression.members);
        }
        ZrCore_Memory_RawFreeWithType(cs->state->global, block->nodes, sizeof(SZrAstNode) * block->count,
                                      ZR_MEMORY_NATIVE_TYPE_ARRAY);
    }
    ZrCore_Array_Free(cs->state, &cs->syntheticNodes);
    ZrCore_Array_Free(cs->state, &cs->destructuredCalls);
    ZrCore_Array_Free(cs->state, &cs->destructuredFunctions);
    ZrCore_Array_Free(cs->state, &cs->declaredTypeImports);
}

void compiler_init_destructured_imports(SZrCompilerState *cs) {
    ZrCore_Array_Init(cs->state, &cs->syntheticNodes, sizeof(SZrSyntheticNodes), ZR_PARSER_INITIAL_CAPACITY_TINY);
    ZrCore_Array_Init(cs->state, &cs->destructuredCalls, sizeof(SZrDestructuredCall), ZR_PARSER_INITIAL_CAPACITY_TINY);
    ZrCore_Array_Init(cs->state, &cs->destructuredFunctions, sizeof(SZrDestructuredFunction),
                      ZR_PARSER_INITIAL_CAPACITY_TINY);
    ZrCore_Array_Init(cs->state, &cs->declaredTypeImports, sizeof(SZrAstNode *), ZR_PARSER_INITIAL_CAPACITY_TINY);
}
