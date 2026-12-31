//
// Created by Auto on 2025/01/XX.
//

#ifndef ZR_VM_PARSER_AST_H
#define ZR_VM_PARSER_AST_H

#include "zr_vm_common/zr_contract_conf.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/string.h"
#include "zr_vm_parser/conf.h"
#include "zr_vm_parser/location.h"
#include "zr_vm_parser/syntax_context.h"

#include <stddef.h>

/* Every parsed node retains its shared strings and native token/context owner. */
typedef struct SZrTokenStream SZrTokenStream;
typedef struct SZrAstOwnership SZrAstOwnership;
typedef struct SZrParserComptimeBudget SZrParserComptimeBudget;

// AST 节点类型枚举
// 参考: zr/src/types/keywords.ts
enum EZrAstNodeType {
    // 顶层
    ZR_AST_SCRIPT,
    ZR_AST_MODULE_DECLARATION,

    // 声明类型
    ZR_AST_STRUCT_DECLARATION,
    ZR_AST_CLASS_DECLARATION,
    ZR_AST_INTERFACE_DECLARATION,
    ZR_AST_ENUM_DECLARATION,
    ZR_AST_FUNCTION_DECLARATION,
    ZR_AST_VARIABLE_DECLARATION,
    /* Preserve the removed test-declaration wire value without retaining its AST kind. */
    ZR_AST_COMPILE_TIME_DECLARATION = ZR_AST_VARIABLE_DECLARATION + 2,
    ZR_AST_EXTERN_BLOCK,
    ZR_AST_EXTERN_FUNCTION_DECLARATION,
    ZR_AST_EXTERN_DELEGATE_DECLARATION,

    // 结构体成员
    /* Preserve the removed intermediate-statement wire value. */
    ZR_AST_STRUCT_FIELD = ZR_AST_EXTERN_DELEGATE_DECLARATION + 2,
    ZR_AST_STRUCT_METHOD,
    ZR_AST_STRUCT_META_FUNCTION,

    // 类成员
    ZR_AST_CLASS_FIELD,
    ZR_AST_CLASS_METHOD,
    ZR_AST_CLASS_PROPERTY,
    ZR_AST_CLASS_META_FUNCTION,

    // 接口成员
    ZR_AST_INTERFACE_FIELD_DECLARATION,
    ZR_AST_INTERFACE_METHOD_SIGNATURE,
    ZR_AST_INTERFACE_PROPERTY_SIGNATURE,
    ZR_AST_INTERFACE_META_SIGNATURE,

    // 枚举成员
    ZR_AST_ENUM_MEMBER,

    // 表达式类型
    ZR_AST_ASSIGNMENT_EXPRESSION,
    ZR_AST_BINARY_EXPRESSION,
    ZR_AST_LOGICAL_EXPRESSION,
    ZR_AST_CONDITIONAL_EXPRESSION,
    ZR_AST_UNARY_EXPRESSION,
    ZR_AST_TYPE_CAST_EXPRESSION,
    ZR_AST_LAMBDA_EXPRESSION,
    ZR_AST_IF_EXPRESSION,
    ZR_AST_SWITCH_EXPRESSION,
    ZR_AST_FUNCTION_CALL,
    ZR_AST_MEMBER_EXPRESSION,
    ZR_AST_PRIMARY_EXPRESSION,
    ZR_AST_IMPORT_EXPRESSION,
    ZR_AST_TYPE_QUERY_EXPRESSION,
    ZR_AST_TYPE_LITERAL_EXPRESSION,
    ZR_AST_PROTOTYPE_REFERENCE_EXPRESSION,
    ZR_AST_CONSTRUCT_EXPRESSION,

    // 字面量类型
    ZR_AST_BOOLEAN_LITERAL,
    ZR_AST_INTEGER_LITERAL,
    ZR_AST_FLOAT_LITERAL,
    ZR_AST_STRING_LITERAL,
    ZR_AST_TEMPLATE_STRING_LITERAL,
    ZR_AST_CHAR_LITERAL,
    ZR_AST_NULL_LITERAL,
    ZR_AST_IDENTIFIER_LITERAL,
    ZR_AST_INTERPOLATED_SEGMENT,

    // 复合字面量
    ZR_AST_ARRAY_LITERAL,
    ZR_AST_OBJECT_LITERAL,
    ZR_AST_KEY_VALUE_PAIR,
    ZR_AST_UNPACK_LITERAL,
    ZR_AST_GENERATOR_EXPRESSION,

    // 语句类型
    ZR_AST_BLOCK,
    ZR_AST_EXPRESSION_STATEMENT,
    ZR_AST_USING_STATEMENT,
    ZR_AST_RETURN_STATEMENT,
    ZR_AST_BREAK_CONTINUE_STATEMENT,
    ZR_AST_THROW_STATEMENT,
    ZR_AST_OUT_STATEMENT,
    ZR_AST_CATCH_CLAUSE,
    ZR_AST_TRY_CATCH_FINALLY_STATEMENT,

    // 循环表达式
    ZR_AST_WHILE_LOOP,
    ZR_AST_FOR_LOOP,
    ZR_AST_FOREACH_LOOP,

    // Switch 相关
    ZR_AST_SWITCH_CASE,
    ZR_AST_SWITCH_DEFAULT,

    // 类型相关
    ZR_AST_TYPE,
    ZR_AST_FUNCTION_TYPE,
    ZR_AST_GENERIC_TYPE,
    ZR_AST_TUPLE_TYPE,
    ZR_AST_GENERIC_DECLARATION,

    // 参数和参数列表
    ZR_AST_PARAMETER,
    ZR_AST_PARAMETER_LIST,

    // 解构
    ZR_AST_DESTRUCTURING_OBJECT,
    ZR_AST_DESTRUCTURING_ARRAY,

    // 装饰器
    ZR_AST_DECORATOR_EXPRESSION,

    // 元函数标识符
    ZR_AST_META_IDENTIFIER,

    // 访问修饰符
    /* Preserve the four removed intermediate-node wire values. */
    ZR_AST_ACCESS_MODIFIER = ZR_AST_META_IDENTIFIER + 5,

    // 属性类型
    ZR_AST_PROPERTY_GET,
    ZR_AST_PROPERTY_SET,

    // Union 类型（新增节点追加在尾部，避免已有 AST 编号漂移）
    ZR_AST_UNION_DECLARATION,
    ZR_AST_UNION_VARIANT,

    // 值类型构造（追加节点，避免已有 AST 编号漂移）
    ZR_AST_STRUCT_INIT_EXPRESSION,

    // 统一属性语法（追加节点，避免已有 AST 编号漂移）
    ZR_AST_PROPERTY_DECLARATION,
    ZR_AST_PROPERTY_ACCESSOR,

    // yield 语句（追加节点，避免已有 AST 编号漂移）
    ZR_AST_YIELD_STATEMENT,

    // await 表达式（追加节点，避免已有 AST 编号漂移）
    ZR_AST_AWAIT_EXPRESSION,

    // 普通调用参数展开（追加节点，避免已有 AST 编号漂移）
    ZR_AST_SPREAD_ARGUMENT,

    // 所有权内建表达式（追加节点，避免已有 AST 编号漂移）
    ZR_AST_OWNERSHIP_INTRINSIC_EXPRESSION,
};

typedef enum EZrAstNodeType EZrAstNodeType;

// 前向声明
typedef struct SZrAstNode SZrAstNode;
typedef struct SZrType SZrType;
typedef struct SZrParameter SZrParameter;
typedef struct SZrGenericDeclaration SZrGenericDeclaration;
typedef struct SZrFunctionType SZrFunctionType;

// AST 节点数组
/**
 * @brief 为 AST 构造及编译辅助视图保存有序的子节点指针。
 * @note 容器拥有 nodes 缓冲区，不定义各节点的所有权：语法树中的拥有型列表
 * 由所属节点的 Ast_Free 路径递归销毁，编译器的借用重排视图只释放容器。
 * 扩容可更换 nodes 地址；不能跨 Add 保存元素槽地址，已有节点指针本身不被克隆。
 */
typedef struct SZrAstNodeArray {
    SZrAstNode **nodes;
    TZrSize count;
    TZrSize capacity;
} SZrAstNodeArray;

// 访问修饰符
enum EZrAccessModifier {
    ZR_ACCESS_PUBLIC,
    ZR_ACCESS_PRIVATE,
    ZR_ACCESS_PROTECTED,
};

typedef enum EZrAccessModifier EZrAccessModifier;

enum EZrOwnershipQualifier {
    ZR_OWNERSHIP_QUALIFIER_NONE = 0,
    ZR_OWNERSHIP_QUALIFIER_UNIQUE,
    ZR_OWNERSHIP_QUALIFIER_SHARED,
    ZR_OWNERSHIP_QUALIFIER_WEAK,
    ZR_OWNERSHIP_QUALIFIER_BORROWED,
    ZR_OWNERSHIP_QUALIFIER_LOANED,
};

typedef enum EZrOwnershipQualifier EZrOwnershipQualifier;

enum EZrOwnershipBuiltinKind {
    ZR_OWNERSHIP_BUILTIN_KIND_NONE = 0,
    ZR_OWNERSHIP_BUILTIN_KIND_UNIQUE = 1,
    ZR_OWNERSHIP_BUILTIN_KIND_SHARE = 2,
    ZR_OWNERSHIP_BUILTIN_KIND_DEGRADE = 3,
    ZR_OWNERSHIP_BUILTIN_KIND_BORROW = 4,
    ZR_OWNERSHIP_BUILTIN_KIND_LOAN = 5,
    ZR_OWNERSHIP_BUILTIN_KIND_WAKE = 6,
    ZR_OWNERSHIP_BUILTIN_KIND_DROP = 7,
    ZR_OWNERSHIP_BUILTIN_KIND_INTO_GC = 9,
    ZR_OWNERSHIP_BUILTIN_KIND_RETURN_LOAN = 10,
};

typedef enum EZrOwnershipBuiltinKind EZrOwnershipBuiltinKind;

enum EZrGenericParameterKind {
    ZR_GENERIC_PARAMETER_TYPE,
    ZR_GENERIC_PARAMETER_CONST_INT,
};

typedef enum EZrGenericParameterKind EZrGenericParameterKind;

enum EZrGenericVariance {
    ZR_GENERIC_VARIANCE_NONE,
    ZR_GENERIC_VARIANCE_IN,
    ZR_GENERIC_VARIANCE_OUT,
};

typedef enum EZrGenericVariance EZrGenericVariance;

enum EZrParameterPassingMode {
    ZR_PARAMETER_PASSING_MODE_VALUE,
    ZR_PARAMETER_PASSING_MODE_IN,
    ZR_PARAMETER_PASSING_MODE_OUT,
    ZR_PARAMETER_PASSING_MODE_REF,
};

typedef enum EZrParameterPassingMode EZrParameterPassingMode;

enum EZrParameterSourcePassingForm {
    ZR_PARAMETER_SOURCE_VALUE = 0,
    ZR_PARAMETER_SOURCE_IN,
    ZR_PARAMETER_SOURCE_REF,
    ZR_PARAMETER_SOURCE_REF_READONLY,
    ZR_PARAMETER_SOURCE_SCOPED_REF,
    ZR_PARAMETER_SOURCE_SCOPED_REF_READONLY,
    ZR_PARAMETER_SOURCE_OUT,
};

typedef enum EZrParameterSourcePassingForm EZrParameterSourcePassingForm;

enum EZrCallArgumentMarker {
    ZR_CALL_ARGUMENT_MARKER_NONE = 0,
    ZR_CALL_ARGUMENT_MARKER_REF,
    ZR_CALL_ARGUMENT_MARKER_OUT,
};

typedef enum EZrCallArgumentMarker EZrCallArgumentMarker;

typedef struct SZrCallArgumentSyntax {
    EZrCallArgumentMarker marker;
    SZrFileRange markerLocation;
} SZrCallArgumentSyntax;

enum EZrDeclarationModifierFlag {
    ZR_DECLARATION_MODIFIER_NONE = 0,
    ZR_DECLARATION_MODIFIER_ABSTRACT = 1 << 0,
    ZR_DECLARATION_MODIFIER_VIRTUAL = 1 << 1,
    ZR_DECLARATION_MODIFIER_OVERRIDE = 1 << 2,
    ZR_DECLARATION_MODIFIER_FINAL = 1 << 3,
    ZR_DECLARATION_MODIFIER_SHADOW = 1 << 4,
    ZR_DECLARATION_MODIFIER_READONLY = 1 << 5,
    ZR_DECLARATION_MODIFIER_REF_LIKE = 1 << 6,
    ZR_DECLARATION_MODIFIER_REF_FIELD = 1 << 7,
    ZR_DECLARATION_MODIFIER_RESOURCE = ZR_TYPE_MODIFIER_FLAG_RESOURCE,
};

typedef enum EZrDeclarationModifierFlag EZrDeclarationModifierFlag;

typedef enum EZrMethodReceiverModifier {
    ZR_METHOD_RECEIVER_DEFAULT = 0,
    ZR_METHOD_RECEIVER_CONST
} EZrMethodReceiverModifier;

typedef enum EZrReferenceAccess {
    ZR_REFERENCE_ACCESS_NONE = 0,
    ZR_REFERENCE_ACCESS_WRITABLE,
    ZR_REFERENCE_ACCESS_READONLY
} EZrReferenceAccess;

// 赋值操作符
typedef struct SZrAssignmentOperator {
    const TZrChar *op; // "=", "+=", "-=", "*=", "/=", "%="
} SZrAssignmentOperator;

// 二元操作符
typedef struct SZrBinaryOperator {
    const TZrChar *op; // "+", "-", "*", "/", "%", "==", "!=", "<", ">", "<=", ">=", "<<", ">>", "|", "^", "&"
} SZrBinaryOperator;

// 一元操作符
typedef struct SZrUnaryOperator {
    const TZrChar *op; // "!", "~", "+", "-", "$", "new"
} SZrUnaryOperator;

// 标识符
typedef struct SZrIdentifier {
    SZrString *name;
    TZrBool isMoveBinding;
    /* Value-copied hygiene identity; spelling remains the original source text. */
    SZrSyntaxContext syntaxContext;
} SZrIdentifier;

// 类型定义
typedef struct SZrType {
    SZrAstNode *name; // Identifier 或 GenericType 或 TupleType
    struct SZrType *subType; // 子类型（可选）
    TZrInt32 dimensions; // 数组维度
    EZrOwnershipQualifier ownershipQualifier; // 特殊所有权限定
    EZrReferenceAccess referenceAccess; // ref/ref readonly TypeRef
    EZrParameterSourcePassingForm parameterForm; /* How the parameter that has this type is declared. */
    TZrBool nullableAnnotation; /* Explicit suffix in source, separate from inferred flow state. */
    TZrBool isScopedReference; // scoped 只约束 region，不参与 TypeId identity
    TZrBool isReadonlyView; // readonly T capability view
    TZrBool isDecoratorPseudoType; // 是否来自 typeof 反射伪类型注解
    TZrBool isImplicitBuiltinType; // 是否由 parser 内部糖语法生成，可绕过显式导入检查
    
    // 数组大小约束
    TZrSize arrayFixedSize;          // 数组固定大小（0表示未固定）
    TZrSize arrayMinSize;            // 数组最小大小
    TZrSize arrayMaxSize;            // 数组最大大小
    TZrBool hasArraySizeConstraint;    // 是否有数组大小约束
    SZrAstNode *arraySizeExpression; // 编译期数组长度表达式（可选）
} SZrType;

// 泛型类型
typedef struct SZrGenericType {
    SZrIdentifier *name;
    SZrAstNodeArray *params; // Type / const expression 数组
    // Exact source span from the generic name through its closing angle.
    SZrFileRange wholeRange;
} SZrGenericType;

// 元组类型
typedef struct SZrTupleType {
    SZrAstNodeArray *elements; // Type 数组
} SZrTupleType;

typedef struct SZrFunctionType {
    struct SZrGenericDeclaration *generic; // 可选
    SZrAstNodeArray *params; // Parameter 数组
    SZrParameter *args; // 可变参数（可选）
    struct SZrType *returnType; // 必选
    SZrFileRange arrowLocation;
} SZrFunctionType;

// 泛型声明
typedef struct SZrGenericDeclaration {
    SZrAstNodeArray *params; // Parameter 数组
} SZrGenericDeclaration;

// 参数
typedef struct SZrParameter {
    SZrIdentifier *name;
    SZrFileRange nameLocation;
    SZrType *typeInfo; // 可选
    SZrAstNode *defaultValue; // 可选表达式
    TZrBool isConst; // 是否为 const 参数
    SZrAstNodeArray *decorators; // DecoratorExpression 数组
    EZrParameterPassingMode passingMode;
    EZrParameterSourcePassingForm sourcePassingForm;
    SZrFileRange passingFormLocation;
    EZrGenericParameterKind genericKind;
    EZrGenericVariance variance;
    SZrAstNodeArray *genericTypeConstraints; // Type 数组
    TZrBool genericRequiresClass;
    TZrBool genericRequiresStruct;
    TZrBool genericRequiresNew;
    TZrBool genericRequiresOwner;
    EZrOwnershipQualifier genericRequiredOwnershipQualifier;
} SZrParameter;

// 字面量节点结构
typedef struct SZrBooleanLiteral {
    TZrBool value;
} SZrBooleanLiteral;

typedef struct SZrIntegerLiteral {
    TZrInt64 value;
    SZrString *literal; // 原始字符串
} SZrIntegerLiteral;

typedef struct SZrFloatLiteral {
    TZrDouble value;
    SZrString *literal;
    TZrBool isSingle; // 是否为单精度
} SZrFloatLiteral;

typedef struct SZrStringLiteral {
    SZrString *value;
    TZrBool hasError;
    SZrString *literal;
} SZrStringLiteral;

typedef struct SZrInterpolatedSegment {
    SZrAstNode *expression;
} SZrInterpolatedSegment;

typedef struct SZrTemplateStringLiteral {
    SZrAstNodeArray *segments; // StringLiteral / InterpolatedSegment
} SZrTemplateStringLiteral;

typedef struct SZrCharLiteral {
    TZrChar value;
    TZrBool hasError;
    SZrString *literal;
} SZrCharLiteral;

// 表达式节点结构
typedef struct SZrBinaryExpression {
    SZrAstNode *left;
    SZrAstNode *right;
    SZrBinaryOperator op;
} SZrBinaryExpression;

typedef struct SZrUnaryExpression {
    SZrUnaryOperator op;
    SZrAstNode *argument;
} SZrUnaryExpression;

typedef struct SZrAwaitExpression {
    SZrAstNode *operand;
} SZrAwaitExpression;

typedef struct SZrTypeCastExpression {
    SZrType *targetType;  // 目标类型
    SZrAstNode *expression;  // 要转换的表达式
} SZrTypeCastExpression;

typedef struct SZrAssignmentExpression {
    SZrAstNode *left;
    SZrAstNode *right;
    SZrAssignmentOperator op;
} SZrAssignmentExpression;

typedef struct SZrConditionalExpression {
    SZrAstNode *test;
    SZrAstNode *consequent;
    SZrAstNode *alternate;
    /* The branches were checked against the type of the place that the value goes to. */
    TZrBool hasTargetType;
    /* The type of that place if it holds a number, otherwise ZR_VALUE_TYPE_NULL. Each branch converts its own value,
     * because converting the result would turn null into a number. */
    EZrValueType targetNumberType;
} SZrConditionalExpression;

typedef struct SZrLogicalExpression {
    SZrAstNode *left;
    SZrAstNode *right;
    const TZrChar *op; // "&&" 或 "||"
} SZrLogicalExpression;

typedef struct SZrLambdaExpression {
    SZrAstNodeArray *params; // Parameter 数组
    SZrParameter *args; // 可变参数（可选）
    SZrAstNode *block;
    SZrType *returnType;
    SZrFileRange returnDelimiterLocation;
    SZrFileRange bodyDelimiterLocation;
    TZrBool isExpressionBody;
    TZrBool isAsync;
} SZrLambdaExpression;

typedef struct SZrIfExpression {
    SZrAstNode *condition;
    SZrAstNode *thenExpr;
    SZrAstNode *elseExpr; // 可选
    TZrBool isStatement;
} SZrIfExpression;

typedef struct SZrSwitchExpression {
    SZrAstNode *expr;
    SZrAstNodeArray *cases; // SwitchCase 数组
    SZrAstNode *defaultCase; // SwitchDefault（可选）
    TZrBool isStatement;
    TZrBool isUnionExhaustive;
} SZrSwitchExpression;

typedef struct SZrSwitchCase {
    SZrAstNode *value;
    SZrAstNode *block;
} SZrSwitchCase;

typedef struct SZrSwitchDefault {
    SZrAstNode *block;
} SZrSwitchDefault;

// 命名参数信息
typedef struct SZrNamedArgument {
    SZrString *name;                    // 参数名（可选，ZR_NULL表示位置参数）
    SZrAstNode *value;                  // 参数值表达式
} SZrNamedArgument;

typedef enum EZrPostfixAccessMode {
    ZR_POSTFIX_ACCESS_DIRECT = 0,
    ZR_POSTFIX_ACCESS_OPTIONAL,
} EZrPostfixAccessMode;

typedef enum EZrOwnershipIntrinsicOperation {
    ZR_OWNERSHIP_INTRINSIC_SHARE = 0,
    ZR_OWNERSHIP_INTRINSIC_DEGRADE,
    ZR_OWNERSHIP_INTRINSIC_WAKE,
    ZR_OWNERSHIP_INTRINSIC_INTO_GC,
    ZR_OWNERSHIP_INTRINSIC_DROP,
} EZrOwnershipIntrinsicOperation;

typedef struct SZrFunctionCall {
    SZrAstNodeArray *args;              // Expression 数组（现有）
    SZrArray *argNames;                 // 参数名数组（SZrString*），可选，与args对应，ZR_NULL表示位置参数
    TZrBool hasNamedArgs;                 // 是否有命名参数
    SZrAstNodeArray *genericArguments;  // Type / const expression 数组（可选）
    SZrArray *argumentMarkers;          // SZrCallArgumentSyntax，与 args 对齐
    EZrPostfixAccessMode accessMode;
} SZrFunctionCall;

typedef struct SZrSpreadArgument {
    SZrAstNode *expression;
} SZrSpreadArgument;

typedef struct SZrMemberExpression {
    SZrAstNode *property;
    TZrBool computed; // true 表示使用 []，false 表示使用 .
    EZrPostfixAccessMode accessMode;
} SZrMemberExpression;

typedef struct SZrOwnershipIntrinsicExpression {
    EZrOwnershipIntrinsicOperation operation;
    SZrAstNode *argument;
    SZrFileRange nameRange;
    SZrFileRange callRange;
} SZrOwnershipIntrinsicExpression;

typedef struct SZrPrimaryExpression {
    SZrAstNode *property;
    SZrAstNodeArray *members; // MemberExpression 或 FunctionCall 数组
    /* The type of the place that the value goes to. It gives "Opt.None" its type arguments. */
    SZrString *targetTypeName;
} SZrPrimaryExpression;

typedef struct SZrImportExpression {
    SZrAstNode *modulePath; // StringLiteral
} SZrImportExpression;

typedef enum EZrTypeQueryKind {
    ZR_TYPE_QUERY_CANONICAL_IDENTITY = 0,
    ZR_TYPE_QUERY_RUNTIME_DESCRIPTOR,
} EZrTypeQueryKind;

typedef struct SZrTypeQueryExpression {
    EZrTypeQueryKind kind;
    SZrAstNode *operand;
    SZrType *typeOperand;
} SZrTypeQueryExpression;

typedef struct SZrTypeLiteralExpression {
    SZrType *typeInfo;
} SZrTypeLiteralExpression;

typedef struct SZrPrototypeReferenceExpression {
    SZrAstNode *target;
} SZrPrototypeReferenceExpression;

typedef struct SZrConstructExpression {
    SZrAstNode *target;
    SZrAstNodeArray *args; // Expression 数组，可选
    SZrArray *argumentMarkers; // SZrCallArgumentSyntax, one for each of args, or ZR_NULL
    EZrOwnershipQualifier ownershipQualifier;
    TZrBool isUsing;
    TZrBool isNew;
    TZrBool isResourceSurface;
    EZrOwnershipBuiltinKind builtinKind;
} SZrConstructExpression;

typedef struct SZrStructInitExpression {
    SZrType *typeInfo;
    SZrAstNodeArray *args;
    SZrArray *argNames;        // SZrString*，与 args 对齐
    SZrArray *argumentMarkers; // SZrCallArgumentSyntax，与 args 对齐
    TZrBool hasNamedArgs;
} SZrStructInitExpression;

// 字面量表达式
typedef struct SZrArrayLiteral {
    SZrAstNodeArray *elements; // Expression 数组
    EZrValueType targetElementType; // element type of the target, or ZR_VALUE_TYPE_NULL when there is no target
} SZrArrayLiteral;

typedef struct SZrObjectLiteral {
    SZrAstNodeArray *properties; // KeyValuePair 数组
} SZrObjectLiteral;

typedef struct SZrKeyValuePair {
    SZrAstNode *key; // Identifier, String, 或 Expression（计算键）
    SZrAstNode *value; // Expression
    TZrBool keyIsComputed; // true when the key came from [expr]
} SZrKeyValuePair;

typedef struct SZrUnpackLiteral {
    SZrAstNode *element;
} SZrUnpackLiteral;

// 生成器表达式（{{}}）
typedef struct SZrGeneratorExpression {
    SZrAstNode *block; // Block，包含 out 语句
} SZrGeneratorExpression;

// 循环表达式
typedef struct SZrWhileLoop {
    SZrAstNode *cond;
    SZrAstNode *block;
    TZrBool isStatement;
} SZrWhileLoop;

typedef struct SZrForLoop {
    SZrAstNode *init; // VariableDeclaration 或 null
    SZrAstNode *cond; // ExpressionStatement 或 null
    SZrAstNode *step; // Expression（可选）
    SZrAstNode *block;
    TZrBool isStatement;
} SZrForLoop;

typedef struct SZrForeachLoop {
    SZrAstNode *pattern; // DestructuringPattern, DestructuringArrayPattern, 或 Identifier
    SZrType *typeInfo; // 可选
    SZrAstNode *expr;
    SZrAstNode *block;
    TZrBool isStatement;
    TZrBool isConst; // immutable `let` iteration binding
} SZrForeachLoop;

// 声明节点结构
typedef struct SZrModuleDeclaration {
    SZrAstNode *name; // StringLiteral
} SZrModuleDeclaration;

typedef struct SZrVariableDeclaration {
    SZrAstNode *pattern; // DestructuringPattern, DestructuringArrayPattern, 或 Identifier
    SZrAstNode *value; // Expression
    SZrType *typeInfo; // 可选
    EZrAccessModifier accessModifier; // 可见性修饰符，默认 ZR_ACCESS_PRIVATE
    TZrBool isConst; // 是否为 const 变量
} SZrVariableDeclaration;

typedef struct SZrFunctionDeclaration {
    SZrIdentifier *name;
    SZrFileRange nameLocation;
    SZrGenericDeclaration *generic; // 可选
    SZrAstNodeArray *params; // Parameter 数组
    SZrParameter *args; // 可变参数（可选）
    SZrType *returnType; // 可选
    SZrAstNode *body; // Block
    SZrAstNodeArray *decorators; // DecoratorExpression 数组
    SZrFileRange fnKeywordLocation;
    SZrFileRange returnDelimiterLocation;
    EZrAccessModifier accessModifier;
    TZrBool isAsync;
    TZrUInt32 overloadIndex; // number of earlier functions with this name in the same scope
} SZrFunctionDeclaration;

// 编译期声明类型
enum EZrCompileTimeDeclarationType {
    ZR_COMPILE_TIME_FUNCTION,
    ZR_COMPILE_TIME_VARIABLE,
    ZR_COMPILE_TIME_STATEMENT,
    ZR_COMPILE_TIME_EXPRESSION
};

typedef enum EZrCompileTimeDeclarationType EZrCompileTimeDeclarationType;

typedef struct SZrCompileTimeDeclaration {
    EZrCompileTimeDeclarationType declarationType;  // FUNCTION, VARIABLE, STATEMENT, EXPRESSION
    SZrAstNode *declaration;                       // 对应的声明节点（函数、变量等）
    SZrAstNode *selectedBranch;                    // active branch for comptime if
    TZrBool isConditionalPruning;
    TZrBool buildFactsEvaluated;
} SZrCompileTimeDeclaration;

typedef struct SZrExternBlock {
    SZrAstNode *libraryName; // StringLiteral
    SZrAstNodeArray *declarations; // ExternFunctionDeclaration / ExternDelegateDeclaration / Struct / Enum
} SZrExternBlock;

typedef struct SZrExternFunctionDeclaration {
    SZrIdentifier *name;
    SZrAstNodeArray *params; // Parameter 数组
    SZrParameter *args; // 可变参数（可选）
    SZrType *returnType; // 可选
    SZrAstNodeArray *decorators; // DecoratorExpression 数组
    EZrAccessModifier accessModifier; // 可见性修饰符，默认 ZR_ACCESS_PRIVATE
} SZrExternFunctionDeclaration;

typedef struct SZrExternDelegateDeclaration {
    SZrIdentifier *name;
    SZrAstNodeArray *params; // Parameter 数组
    SZrParameter *args; // 可变参数（可选）
    SZrType *returnType; // 可选
    SZrAstNodeArray *decorators; // DecoratorExpression 数组
    EZrAccessModifier accessModifier; // 可见性修饰符，默认 ZR_ACCESS_PRIVATE
} SZrExternDelegateDeclaration;

typedef struct SZrStructDeclaration {
    SZrIdentifier *name;
    SZrGenericDeclaration *generic; // 可选
    SZrAstNodeArray *inherits; // Type 数组
    SZrAstNodeArray *members; // StructField, StructMethod, StructMetaFunction 数组
    SZrAstNode *defaultConstructor; // runs the field initializers of a struct that declares no constructor; or null
    SZrAstNodeArray *decorators; // DecoratorExpression 数组
    TZrBool isReadonly; // readonly struct contextual declaration
    TZrBool isRefLike; // ref struct contextual declaration
    EZrAccessModifier accessModifier; // 可见性修饰符，默认 ZR_ACCESS_PRIVATE
} SZrStructDeclaration;

typedef struct SZrStructField {
    SZrAstNodeArray *decorators;
    EZrAccessModifier access;
    TZrBool isStatic;
    TZrBool reservedRemovedUsingManaged; // reserved ABI slot; must remain false
    TZrBool isConst; // 是否为 const 字段
    SZrIdentifier *name;
    SZrType *typeInfo; // 可选
    SZrAstNode *init; // 可选表达式
} SZrStructField;

typedef struct SZrStructMethod {
    SZrAstNodeArray *decorators;
    EZrAccessModifier access;
    TZrBool isStatic;
    EZrMethodReceiverModifier receiverModifier;
    TZrBool isImplicitReadonlyReceiver;
    TZrBool isAsync;
    EZrOwnershipQualifier receiverQualifier;
    SZrIdentifier *name;
    SZrGenericDeclaration *generic; // 可选
    SZrAstNodeArray *params; // Parameter 数组
    SZrParameter *args; // 可变参数（可选）
    SZrType *returnType; // 可选
    SZrAstNode *body; // Block
} SZrStructMethod;

typedef struct SZrStructMetaFunction {
    EZrAccessModifier access;
    TZrBool isStatic;
    SZrIdentifier *meta; // MetaIdentifier
    SZrFileRange nameLocation; // @ and identifier, excluding the signature and body
    SZrAstNodeArray *params; // Parameter 数组
    SZrParameter *args; // 可变参数（可选）
    SZrType *returnType; // 可选
    SZrAstNode *body; // Block
} SZrStructMetaFunction;

typedef struct SZrEnumDeclaration {
    SZrIdentifier *name;
    SZrType *baseType; // 可选，继承类型（int, string, float, bool）
    SZrAstNodeArray *members; // EnumMember 数组
    SZrAstNodeArray *decorators; // DecoratorExpression 数组
    EZrAccessModifier accessModifier; // 可见性修饰符，默认 ZR_ACCESS_PRIVATE
} SZrEnumDeclaration;

typedef struct SZrEnumMember {
    SZrIdentifier *name;
    SZrAstNode *value; // 可选表达式
    SZrAstNodeArray *decorators; // DecoratorExpression 数组
} SZrEnumMember;

typedef enum EZrUnionVariantKind {
    ZR_UNION_VARIANT_UNIT,
    ZR_UNION_VARIANT_TUPLE,
    ZR_UNION_VARIANT_STRUCT,
} EZrUnionVariantKind;

typedef struct SZrUnionDeclaration {
    SZrIdentifier *name;
    SZrGenericDeclaration *generic; // 可选
    SZrAstNodeArray *variants; // UnionVariant 数组
    SZrAstNodeArray *decorators; // DecoratorExpression 数组
    EZrAccessModifier accessModifier; // 可见性修饰符，默认 ZR_ACCESS_PRIVATE
} SZrUnionDeclaration;

typedef struct SZrUnionVariant {
    SZrIdentifier *name;
    EZrUnionVariantKind kind;
    SZrAstNodeArray *fields; // Parameter 数组（tuple/struct variant）
    SZrAstNodeArray *decorators; // DecoratorExpression 数组
    TZrBool isDefaultUsingVariant; // @Variant: using default guard variant
} SZrUnionVariant;

// 类声明
typedef struct SZrClassDeclaration {
    SZrIdentifier *name;
    SZrFileRange nameLocation;
    SZrGenericDeclaration *generic; // 可选
    SZrAstNodeArray *inherits; // Type 数组
    SZrAstNodeArray *members; // ClassField, ClassMethod, ClassProperty, ClassMetaFunction 数组
    SZrAstNodeArray *decorators; // DecoratorExpression 数组
    EZrAccessModifier accessModifier; // 可见性修饰符，默认 ZR_ACCESS_PRIVATE
    TZrBool isOwned;
    TZrUInt32 modifierFlags;
} SZrClassDeclaration;

// 类字段
typedef struct SZrClassField {
    SZrAstNodeArray *decorators;
    EZrAccessModifier access;
    TZrBool isStatic;
    TZrBool reservedRemovedUsingManaged; // reserved ABI slot; must remain false
    TZrBool isConst; // 是否为 const 字段
    SZrIdentifier *name;
    SZrFileRange nameLocation;
    SZrType *typeInfo; // 可选
    SZrAstNode *init; // 可选表达式
} SZrClassField;

// 类方法
typedef struct SZrClassMethod {
    SZrAstNodeArray *decorators;
    EZrAccessModifier access;
    TZrBool isStatic;
    TZrUInt32 modifierFlags;
    EZrMethodReceiverModifier receiverModifier;
    TZrBool isAsync;
    EZrOwnershipQualifier receiverQualifier;
    SZrIdentifier *name;
    SZrFileRange nameLocation;
    SZrGenericDeclaration *generic; // 可选
    SZrAstNodeArray *params; // Parameter 数组
    SZrParameter *args; // 可变参数（可选）
    SZrType *returnType; // 可选
    SZrAstNode *body; // Block
} SZrClassMethod;

// 类属性
typedef struct SZrClassProperty {
    SZrAstNodeArray *decorators;
    EZrAccessModifier access;
    TZrBool isStatic;
    TZrUInt32 modifierFlags;
    SZrAstNode *modifier; // PropertyGet 或 PropertySet 节点
} SZrClassProperty;

// 类元函数
typedef struct SZrClassMetaFunction {
    EZrAccessModifier access;
    TZrBool isStatic;
    EZrMethodReceiverModifier receiverModifier;
    TZrUInt32 modifierFlags;
    SZrIdentifier *meta; // MetaIdentifier
    SZrFileRange nameLocation; // @ and identifier, excluding the signature and body
    SZrAstNodeArray *params; // Parameter 数组
    SZrParameter *args; // 可变参数（可选）
    TZrBool hasSuperCall; // 是否显式声明了 super(...)
    SZrAstNodeArray *superArgs; // Expression 数组（可选）
    SZrArray *superArgumentMarkers; // SZrCallArgumentSyntax, one for each of superArgs, or ZR_NULL
    SZrFileRange superCallRange; // super(...) 的精确调用范围
    SZrType *returnType; // 可选
    SZrAstNode *body; // Block
} SZrClassMetaFunction;

// 属性 Getter
typedef struct SZrPropertyGet {
    TZrUInt32 modifierFlags;
    SZrIdentifier *name;
    SZrFileRange nameLocation;
    SZrType *targetType; // 可选
    SZrAstNode *body; // Block
} SZrPropertyGet;

// 属性 Setter
typedef struct SZrPropertySet {
    TZrUInt32 modifierFlags;
    SZrIdentifier *name;
    SZrFileRange nameLocation;
    SZrIdentifier *param;
    SZrType *targetType; // 可选
    SZrAstNode *body; // Block
} SZrPropertySet;

typedef enum EZrPropertyAccessorKind {
    ZR_PROPERTY_ACCESSOR_GET = 0,
    ZR_PROPERTY_ACCESSOR_SET,
    ZR_PROPERTY_ACCESSOR_INIT
} EZrPropertyAccessorKind;

typedef enum EZrPropertyAccessorBodyKind {
    ZR_PROPERTY_ACCESSOR_BODY_BODYLESS = 0,
    ZR_PROPERTY_ACCESSOR_BODY_EXPRESSION,
    ZR_PROPERTY_ACCESSOR_BODY_BLOCK
} EZrPropertyAccessorBodyKind;

// class/struct/resource/interface 共用的 property 声明。
typedef struct SZrPropertyDeclaration {
    SZrAstNodeArray *decorators;
    EZrAccessModifier access;
    TZrBool isStatic;
    TZrUInt32 modifierFlags;
    SZrIdentifier *name;
    SZrFileRange nameLocation;
    SZrType *typeInfo;
    SZrAstNodeArray *accessors;
} SZrPropertyDeclaration;

typedef struct SZrPropertyAccessor {
    EZrPropertyAccessorKind kind;
    EZrAccessModifier access;
    TZrBool hasAccessOverride;
    EZrPropertyAccessorBodyKind bodyKind;
    SZrAstNode *body;
    SZrFileRange keywordLocation;
    TZrBool isReferenceResult;
    SZrFileRange referenceLocation;
} SZrPropertyAccessor;

// 接口声明
typedef struct SZrInterfaceDeclaration {
    SZrIdentifier *name;
    SZrGenericDeclaration *generic; // 可选
    SZrAstNodeArray *inherits; // Type 数组
    SZrAstNodeArray *members; // InterfaceFieldDeclaration, InterfaceMethodSignature, InterfacePropertySignature,
                              // InterfaceMetaSignature 数组
    EZrAccessModifier accessModifier; // 可见性修饰符，默认 ZR_ACCESS_PRIVATE
} SZrInterfaceDeclaration;

// 接口字段声明
typedef struct SZrInterfaceFieldDeclaration {
    EZrAccessModifier access;
    TZrBool isConst; // 是否为 const 字段
    SZrIdentifier *name;
    SZrFileRange nameLocation;
    SZrType *typeInfo; // 可选
} SZrInterfaceFieldDeclaration;

// 接口方法签名
typedef struct SZrInterfaceMethodSignature {
    EZrAccessModifier access;
    EZrMethodReceiverModifier receiverModifier;
    SZrIdentifier *name;
    SZrGenericDeclaration *generic; // 可选
    SZrAstNodeArray *params; // Parameter 数组
    SZrParameter *args; // 可变参数（可选）
    SZrType *returnType; // 可选
} SZrInterfaceMethodSignature;

// 接口属性签名
typedef struct SZrInterfacePropertySignature {
    EZrAccessModifier access;
    TZrBool hasGet;
    TZrBool hasSet;
    SZrIdentifier *name;
    SZrType *typeInfo; // 可选
} SZrInterfacePropertySignature;

// 接口元函数签名
typedef struct SZrInterfaceMetaSignature {
    EZrAccessModifier access;
    SZrIdentifier *meta; // MetaIdentifier
    SZrAstNodeArray *params; // Parameter 数组
    SZrParameter *args; // 可变参数（可选）
    SZrType *returnType; // 可选
} SZrInterfaceMetaSignature;

// 语句节点结构
typedef struct SZrBlock {
    SZrAstNodeArray *body; // Statement 数组
    TZrBool isStatement;
} SZrBlock;

typedef struct SZrExpressionStatement {
    SZrAstNode *expr;
} SZrExpressionStatement;

typedef enum EZrUsingGuardKind {
    ZR_USING_GUARD_DROP = 0,
    ZR_USING_GUARD_PATTERN,
    ZR_USING_GUARD_PLUGIN
} EZrUsingGuardKind;

typedef struct SZrUsingStatement {
    SZrAstNode *resource;
    SZrAstNode *body; // Block（可选，仅 using (expr) { ... }）
    TZrBool isBlockScoped;
    EZrUsingGuardKind guardKind;
    SZrAstNode *pattern; // pattern guard 的绑定模式，或 plugin guard 的绑定名
    SZrType *guardTypeInfo; // Optional: var [x]: Union.Variant = resource
    SZrAstNode *elseBody; // Guard 未命中时的可选 else block
} SZrUsingStatement;

typedef struct SZrReturnStatement {
    SZrAstNode *expr; // 可选表达式
    TZrBool isReferenceReturn;
    SZrFileRange referenceLocation;
} SZrReturnStatement;

typedef struct SZrBreakContinueStatement {
    TZrBool isBreak;
    SZrAstNode *expr; // 可选表达式
} SZrBreakContinueStatement;

typedef struct SZrThrowStatement {
    SZrAstNode *expr;
} SZrThrowStatement;

typedef struct SZrOutStatement {
    SZrAstNode *expr;
} SZrOutStatement;

typedef struct SZrYieldStatement {
    SZrAstNode *expr;
} SZrYieldStatement;

typedef struct SZrCatchClause {
    SZrAstNodeArray *pattern; // Parameter 数组（可选）
    SZrAstNode *block; // Block
} SZrCatchClause;

typedef struct SZrTryCatchFinallyStatement {
    SZrAstNode *block;
    SZrAstNodeArray *catchClauses; // CatchClause 数组（可选）
    SZrAstNode *finallyBlock; // Block（可选）
} SZrTryCatchFinallyStatement;

// 解构
typedef struct SZrDestructuringObject {
    SZrAstNodeArray *keys; // Identifier 或 KeyValuePair 数组
} SZrDestructuringObject;

typedef struct SZrDestructuringArray {
    SZrAstNodeArray *keys; // Identifier 数组
} SZrDestructuringArray;

// 装饰器
typedef struct SZrDecoratorExpression {
    SZrAstNode *expr;
} SZrDecoratorExpression;

// 元函数标识符
typedef struct SZrMetaIdentifier {
    SZrIdentifier *name;
} SZrMetaIdentifier;

// Script 节点
typedef struct SZrScript {
    SZrAstNode *moduleName; // ModuleDeclaration（可选）
    SZrAstNodeArray *statements; // TopLevelStatement 数组
    SZrTokenStream *tokenStream; // retained by parser-owned script roots when present
    SZrSyntaxContextTable *syntaxContextTable; // retained owner for identifier contexts
} SZrScript;

// AST 节点联合体
// 所有节点都包含 type 和 location
typedef struct SZrAstNode {
    EZrAstNodeType type;
    SZrFileRange location;
    SZrAstOwnership *ownership;

    union {
        // 顶层
        SZrScript script;
        SZrModuleDeclaration moduleDeclaration;

        // 声明
        SZrStructDeclaration structDeclaration;
        SZrClassDeclaration classDeclaration;
        SZrInterfaceDeclaration interfaceDeclaration;
        SZrEnumDeclaration enumDeclaration;
        SZrFunctionDeclaration functionDeclaration;
        SZrCompileTimeDeclaration compileTimeDeclaration;
        SZrExternBlock externBlock;
        SZrExternFunctionDeclaration externFunctionDeclaration;
        SZrExternDelegateDeclaration externDelegateDeclaration;
        SZrVariableDeclaration variableDeclaration;

        // 结构体成员
        SZrStructField structField;
        SZrStructMethod structMethod;
        SZrStructMetaFunction structMetaFunction;

        // 类成员
        SZrClassField classField;
        SZrClassMethod classMethod;
        SZrClassProperty classProperty;
        SZrClassMetaFunction classMetaFunction;
        SZrPropertyDeclaration propertyDeclaration;
        SZrPropertyAccessor propertyAccessor;

        // 接口成员
        SZrInterfaceFieldDeclaration interfaceFieldDeclaration;
        SZrInterfaceMethodSignature interfaceMethodSignature;
        SZrInterfacePropertySignature interfacePropertySignature;
        SZrInterfaceMetaSignature interfaceMetaSignature;

        // 属性
        SZrPropertyGet propertyGet;
        SZrPropertySet propertySet;

        // 枚举成员
        SZrEnumMember enumMember;

        // 表达式
        SZrBinaryExpression binaryExpression;
        SZrUnaryExpression unaryExpression;
        SZrAwaitExpression awaitExpression;
        SZrTypeCastExpression typeCastExpression;
        SZrAssignmentExpression assignmentExpression;
        SZrConditionalExpression conditionalExpression;
        SZrLogicalExpression logicalExpression;
        SZrLambdaExpression lambdaExpression;
        SZrIfExpression ifExpression;
        SZrSwitchExpression switchExpression;
        SZrFunctionCall functionCall;
        SZrSpreadArgument spreadArgument;
        SZrMemberExpression memberExpression;
        SZrPrimaryExpression primaryExpression;
        SZrImportExpression importExpression;
        SZrTypeQueryExpression typeQueryExpression;
        SZrTypeLiteralExpression typeLiteralExpression;
        SZrPrototypeReferenceExpression prototypeReferenceExpression;
        SZrConstructExpression constructExpression;
        SZrOwnershipIntrinsicExpression ownershipIntrinsicExpression;
        SZrStructInitExpression structInitExpression;

        // 字面量
        SZrBooleanLiteral booleanLiteral;
        SZrIntegerLiteral integerLiteral;
        SZrFloatLiteral floatLiteral;
        SZrStringLiteral stringLiteral;
        SZrTemplateStringLiteral templateStringLiteral;
        SZrCharLiteral charLiteral;
        SZrInterpolatedSegment interpolatedSegment;

        // 复合字面量
        SZrArrayLiteral arrayLiteral;
        SZrObjectLiteral objectLiteral;
        SZrKeyValuePair keyValuePair;
        SZrUnpackLiteral unpackLiteral;
        SZrGeneratorExpression generatorExpression;

        // 循环
        SZrWhileLoop whileLoop;
        SZrForLoop forLoop;
        SZrForeachLoop foreachLoop;

        // Switch
        SZrSwitchCase switchCase;
        SZrSwitchDefault switchDefault;

        // 语句
        SZrBlock block;
        SZrExpressionStatement expressionStatement;
        SZrUsingStatement usingStatement;
        SZrReturnStatement returnStatement;
        SZrBreakContinueStatement breakContinueStatement;
        SZrThrowStatement throwStatement;
        SZrOutStatement outStatement;
        SZrYieldStatement yieldStatement;
        SZrCatchClause catchClause;
        SZrTryCatchFinallyStatement tryCatchFinallyStatement;
        // 类型
        SZrType type;
        SZrFunctionType functionType;
        SZrGenericType genericType;
        SZrTupleType tupleType;
        SZrGenericDeclaration genericDeclaration;

        // 参数
        SZrParameter parameter;

        // 解构
        SZrDestructuringObject destructuringObject;
        SZrDestructuringArray destructuringArray;

        // 其他
        SZrIdentifier identifier;
        SZrDecoratorExpression decoratorExpression;
        SZrMetaIdentifier metaIdentifier;

        // Union 类型（新增数据追加在尾部，避免扰动既有布局约定）
        SZrUnionDeclaration unionDeclaration;
        SZrUnionVariant unionVariant;
    } data;
} SZrAstNode;

// AST 节点数组操作
/**
 * @brief 在收集语法节点或构造借用视图前建立空列表。
 * @pre state/global 分配器存活，并与后续 Add/Free 使用的分配器一致。
 * @return initialCapacity 非零时使用该初始容量，零时使用 SMALL 默认值；
 * 任一原生分配失败或尺寸溢出返回 NULL，不在此入口发布解析诊断或触发
 * GC 分配重试。此兼容入口委托给 NewBudget 的未计费事务实现。
 * @note 调用方须检查 NULL，清理尚未交接的节点并决定解析失败如何传播。
 */
ZR_PARSER_API SZrAstNodeArray *ZrParser_AstNodeArray_New(SZrState *state, TZrSize initialCapacity);
/**
 * @brief Create an AST node array with optional transactional heap metering.
 * @param budget NULL disables accounting for compatibility callers.
 * @note Container and backing storage are reserved and committed together;
 *       allocation failure leaves the budget unchanged.
 */
ZR_PARSER_API SZrAstNodeArray *ZrParser_AstNodeArray_NewBudget(
        SZrState *state,
        TZrSize initialCapacity,
        SZrParserComptimeBudget *budget);
/**
 * @brief 按调用顺序登记已构造节点，供后续 AST 遍历或参数重排消费。
 * @pre 非空 array 使用与 New 相同的分配器；同一容器的 Add/Free 由调用方串行协调。
 * @note NULL array/node 被忽略。增长分配失败时保留原缓冲区和 count，返回 void；
 * 调用结束不能当作节点交接成功的确认，调用方须核对 count 并保留未登记节点的清理责任。
 * 列表只保存指针，节点归属由拥有型 AST 或借用视图的调用链决定。
 */
ZR_PARSER_API void ZrParser_AstNodeArray_Add(SZrState *state, SZrAstNodeArray *array, SZrAstNode *node);
/**
 * @brief Append one node, returning false when growth or validation fails.
 * @param budget NULL disables accounting for compatibility callers.
 * @note The node is borrowed/adopted only on success and is never destroyed
 *       by this function. A failed growth leaves pointer, capacity, and count
 *       unchanged.
 */
ZR_PARSER_API TZrBool ZrParser_AstNodeArray_TryAddBudget(
        SZrState *state,
        SZrAstNodeArray *array,
        SZrAstNode *node,
        SZrParserComptimeBudget *budget);
/**
 * @brief 结束节点列表或借用重排视图的容器生命周期。
 * @pre 非空 array 使用与 New 相同且仍存活的 state/global 分配器。
 * @note NULL array 可直接忽略；仅释放指针缓冲区和容器，不递归销毁节点。
 * 拥有型 AST 按其析构策略另行释放元素；借用视图不得销毁所引用的原 AST。
 */
ZR_PARSER_API void ZrParser_AstNodeArray_Free(SZrState *state, SZrAstNodeArray *array);

// AST 节点创建辅助函数（将在 parser.c 中实现）
// 这些函数用于创建各种类型的 AST 节点

#endif // ZR_VM_PARSER_AST_H
