//
// Created by Auto on 2025/01/XX.
//

#ifndef ZR_VM_PARSER_PARSER_H
#define ZR_VM_PARSER_PARSER_H

#include "zr_vm_parser/conf.h"
#include "zr_vm_parser/lexer.h"
#include "zr_vm_parser/comptime_contract.h"
#include "zr_vm_parser/token_stream.h"
#include "zr_vm_parser/ast.h"
#include "zr_vm_parser/diagnostic_builder.h"
#include "zr_vm_parser/location.h"
#include "zr_vm_core/state.h"

/** @brief 兼容的文本诊断回调；location 与 message 仅供本次调用借用。 */
typedef void (*TZrParserErrorCallback)(TZrPtr userData,
                                       const SZrFileRange *location,
                                       const TZrChar *message,
                                       EZrToken token);

/** @brief 结构化诊断回调；诊断对象及内部数组在回调返回后可被释放。 */
typedef void (*TZrParserStructuredErrorCallback)(TZrPtr userData,
                                                const SZrStructuredDiagnostic *diagnostic,
                                                EZrToken token);

/** @brief 持有 lexer 游标、错误标志及可选诊断接收端的单次解析状态。
 * @note Init 分配 lexer，Free 只释放该游标；源文本、源名、回调 userData 和返回的 AST
 *       均由调用方管理。回调应在解析前设置，错误文本字段可能借用临时缓冲。 */
typedef struct SZrParserState {
    SZrLexState *lexer;           // 词法分析器
    SZrState *state;              // VM 状态
    SZrFileRange currentLocation; // 当前位置
    TZrBool hasError;               // 是否有错误
    TZrBool hasFatalError;          // production parsing cannot return an AST after removed legacy syntax
    const TZrChar *errorMessage;    // 错误消息
    TZrParserErrorCallback errorCallback; // 旧错误回调（可选）
    TZrParserStructuredErrorCallback structuredErrorCallback; // 结构化错误回调（可选）
    TZrPtr errorUserData;             // 错误回调用户数据
    TZrBool suppressErrorOutput;      // 是否抑制 stderr 输出
    TZrBool enableLegacyMigrationParsing; // 仅供显式 migration frontend 捕获旧语法修复
    /* Shared by recursive grammar paths, including nested template parsers. */
    TZrUInt32 recursionDepth;
    TZrBool hasNestingError;
    TZrBool nestingErrorReported;
} SZrParserState;

/* Leave headroom for semantic analysis and AST cleanup on native thread stacks. */
#define ZR_PARSER_MAX_RECURSION_DEPTH 256u

/** @brief 初始化状态并预读第一个 token；词法状态对象分配失败时设置 hasError。
 * @pre ps、state、source 非空，源字节在 State_Free 前有效。
 * @note 预读发生在调用方安装回调及 suppressErrorOutput 之前。 */
ZR_PARSER_API void ZrParser_State_Init(SZrParserState *ps, SZrState *state, const TZrChar *source, TZrSize sourceLength, SZrString *sourceName);

/** @brief Initialize parser state over a retained native TokenStream. */
ZR_PARSER_API void ZrParser_State_InitWithTokenStream(
        SZrParserState *ps,
        SZrState *state,
        const SZrTokenStream *stream,
        SZrString *sourceName);
/* Share the current expansion budget while parsing. The budget need only
 * outlive the parser state; returned AST ownership detaches at State_Free. */
ZR_PARSER_API void ZrParser_State_InitWithTokenStreamBudget(
        SZrParserState *ps, SZrState *state, const SZrTokenStream *stream,
        SZrString *sourceName, SZrParserComptimeBudget *budget);

/** @brief 释放 lexer 游标及缓冲，可接受空指针；不释放源文本或已返回的 AST。 */
ZR_PARSER_API void ZrParser_State_Free(SZrParserState *ps);

/** @brief 从当前 token 解析脚本，供编译器、LSP 与迁移入口复用已配置的状态。
 * @return AST 由调用方用 ZrParser_Ast_Free 释放；失败或禁止的旧语法返回空。
 * @note 普通语法错误可能被恢复并仍返回 AST，调用方还应检查诊断回调及错误状态。
 *       留在 EOS 上的词法错误（未闭合块注释）没有可恢复的节点，报告后返回空；
 *       State_Init 已记下的首 token 词法错误也在这里补报一次再返回空。 */
ZR_PARSER_API SZrAstNode *ZrParser_ParseWithState(SZrParserState *ps);

/** @brief 将已初始化解析器向前推进到原源文本中的精确 token 起点。
 * @return 空白、注释、文件末尾、无效偏移或已越过目标时返回假；不会倒退。 */
ZR_PARSER_API TZrBool ZrParser_State_SeekToTokenStart(
        SZrParserState *ps,
        TZrSize sourceOffset);

/** @brief 从当前 token 解析一个顶层语句，供 LSP 局部声明重解析使用。
 * @return 成功的节点归调用方，用 ZrParser_Ast_Free 释放；错误时返回空。 */
ZR_PARSER_API SZrAstNode *ZrParser_ParseTopLevelStatementWithState(SZrParserState *ps);

/** @brief 从当前状态解析单个完整表达式，供片段解析使用。
 * @return 成功的节点归调用方，用 ZrParser_Ast_Free 释放；错误时返回空。
 * @note 表达式后的多余 token 与未闭合块注释都算错误；恰好在末尾闭合的注释合法。 */
ZR_PARSER_API SZrAstNode *ZrParser_ParseExpressionWithState(SZrParserState *ps);

/** @brief 初始化临时状态、解析完整脚本并释放游标。
 * @return 返回的 AST 归调用方；函数不释放 source 或 sourceName。 */
ZR_PARSER_API SZrAstNode *ZrParser_Parse(SZrState *state, const TZrChar *source, TZrSize sourceLength, SZrString *sourceName);

/** @brief Parse an owned token stream directly without display/re-lex. */
ZR_PARSER_API SZrAstNode *ZrParser_ParseTokenStream(
        SZrState *state,
        const SZrTokenStream *stream,
        SZrString *sourceName);

/* Preorder over owning AST edges. A missing visitor, unknown node shape, or
 * callback refusal terminates the traversal and returns false. */
typedef TZrBool (*TZrParserAstVisitor)(const SZrAstNode *node, void *context);
ZR_PARSER_API TZrBool ZrParser_Ast_Visit(SZrAstNode *root, TZrParserAstVisitor visitor, void *context);
/* The next argument that a call, a constructor call or super(...) passes with `ref` or `out`, or ZR_NULL.
 * *index starts at 0 and is moved past the result. */
ZR_PARSER_API SZrAstNode *ZrParser_Ast_NextReferenceArgument(const SZrAstNode *node, TZrSize *index);
/* Whether a function inside root can use a variable of root with this name. Can also be true when the function has a
 * variable of that name itself. */
ZR_PARSER_API TZrBool ZrParser_Ast_NestedFunctionUsesName(SZrAstNode *root, SZrString *name);
/* The same for a function that passes the variable on with `ref` or `out`. Without a name, for any variable. */
ZR_PARSER_API TZrBool ZrParser_Ast_NestedFunctionPassesReference(SZrAstNode *root, SZrString *name);
/* Whether root passes the variable, or a member of it, by reference to a function of the script that can return a
 * function. The returned function can keep the reference. */
ZR_PARSER_API TZrBool ZrParser_Ast_ReturnedFunctionCanKeepReference(SZrAstNode *root, SZrAstNode *script, SZrString *name);

/** @brief 递归释放解析器构造的 AST 子树及节点数组，不释放 VM 字符串。 */
ZR_PARSER_API void ZrParser_Ast_Free(SZrState *state, SZrAstNode *node);

#endif //ZR_VM_PARSER_PARSER_H

