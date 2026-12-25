//
// Created by Auto on 2025/01/XX.
//

#ifndef ZR_AST_CONSTANTS_H
#define ZR_AST_CONSTANTS_H

#include "zr_vm_common/zr_common_conf.h"

// AST 节点的跨模块线格式编号：core 读取编译产物时不能依赖 parser 头，已写入格式的编号不可重排。
// AST节点类型常量（用于序列化数据，避免依赖parser模块）
// 这些值必须与zr_vm_parser/ast.h中的EZrAstNodeType枚举值保持一致。
// 当前声明区段包含：
// ZR_AST_EXTERN_BLOCK=10, ZR_AST_EXTERN_FUNCTION_DECLARATION=11,
// ZR_AST_EXTERN_DELEGATE_DECLARATION=12, removed/reserved wire value=13,
// ZR_AST_STRUCT_FIELD=14, ZR_AST_STRUCT_METHOD=15, ZR_AST_STRUCT_META_FUNCTION=16
// ZR_AST_CLASS_FIELD=17, ZR_AST_CLASS_METHOD=18, ZR_AST_CLASS_PROPERTY=19,
// ZR_AST_CLASS_META_FUNCTION=20
#define ZR_AST_CONSTANT_REMOVED_INTERMEDIATE_STATEMENT 13
#define ZR_AST_CONSTANT_STRUCT_FIELD 14
#define ZR_AST_CONSTANT_STRUCT_METHOD 15
#define ZR_AST_CONSTANT_STRUCT_META_FUNCTION 16
#define ZR_AST_CONSTANT_CLASS_FIELD 17
#define ZR_AST_CONSTANT_CLASS_METHOD 18
#define ZR_AST_CONSTANT_CLASS_PROPERTY 19
#define ZR_AST_CONSTANT_CLASS_META_FUNCTION 20

// 表达式常量（与 zr_vm_parser/ast.h 保持一致）
// ZR_AST_ASSIGNMENT_EXPRESSION=26 ... ZR_AST_PRIMARY_EXPRESSION=37,
// ZR_AST_IMPORT_EXPRESSION=38
#define ZR_AST_CONSTANT_IMPORT_EXPRESSION 38

// Union 常量（追加节点，避免 parser 头泄漏到 core runtime）
// ZR_AST_UNION_DECLARATION=89, ZR_AST_UNION_VARIANT=90
#define ZR_AST_CONSTANT_UNION_DECLARATION 89
#define ZR_AST_CONSTANT_UNION_VARIANT 90

// 追加的统一属性节点（保持与 parser EZrAstNodeType 数值一致）
// ZR_AST_STRUCT_INIT_EXPRESSION=91, ZR_AST_PROPERTY_DECLARATION=92
#define ZR_AST_CONSTANT_PROPERTY_DECLARATION 92

// 访问修饰符由 parser 写出、core 读取；值与 parser 枚举同步才能保留成员可见性语义。
// 访问修饰符常量（用于序列化数据，避免依赖parser模块）
// 这些值必须与zr_vm_parser/ast.h中的EZrAccessModifier枚举值保持一致
#define ZR_ACCESS_CONSTANT_PUBLIC 0
#define ZR_ACCESS_CONSTANT_PRIVATE 1
#define ZR_ACCESS_CONSTANT_PROTECTED 2

// Compiled member modifier bits shared by parser serialization and core layout readers.
#define ZR_COMPILED_MEMBER_MODIFIER_REF_FIELD ((TZrUInt32)(1u << 7u))
// A struct field that keeps a class, interface, enum, array or function reference in a full value slot.
#define ZR_COMPILED_MEMBER_MODIFIER_REFERENCE_FIELD ((TZrUInt32)(1u << 10u))

#endif // ZR_AST_CONSTANTS_H
