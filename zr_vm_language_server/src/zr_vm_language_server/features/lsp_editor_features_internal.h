#ifndef ZR_VM_LANGUAGE_SERVER_LSP_EDITOR_FEATURES_INTERNAL_H
#define ZR_VM_LANGUAGE_SERVER_LSP_EDITOR_FEATURES_INTERNAL_H

#include "interface/lsp_interface_internal.h"
#include "zr_vm_parser/formatter.h"

/** @brief 为编辑器结果创建 VM 字符串；结果随 state 管理，不能按 malloc 缓冲释放。 */
SZrString *lsp_editor_create_string(SZrState *state, const TZrChar *text, TZrSize length);
/** @brief 从已打开文档取得版本句柄；读取内容时还须单独获取 owned snapshot。 */
SZrFileVersion *lsp_editor_get_file_version(SZrLspContext *context, SZrString *uri);
/**
 * @brief 将同一份 UTF-8 内容的字节偏移转成内部 UTF-16 位置，供格式化、折叠与编辑范围使用。
 * @note 列数与诊断、inlay 共用位置编解码器；CRLF 的 CR 不单独占列。
 */
SZrLspPosition lsp_editor_position_from_offset(const TZrChar *content,
                                               TZrSize contentLength,
                                               TZrSize offset);
/** @brief 为整行格式化和选择范围查找行起点；超出文档的行收敛到文末。 */
TZrSize lsp_editor_line_start_offset(const TZrChar *content,
                                     TZrSize contentLength,
                                     TZrInt32 line);
/** @brief 取得不含 CRLF 终止符的行末偏移；调用方决定编辑是否覆盖换行。 */
TZrSize lsp_editor_line_end_offset(const TZrChar *content,
                                   TZrSize contentLength,
                                   TZrInt32 line);
/** @brief 用同一份内容构造编辑范围；两个偏移必须来自该内容的字节坐标。 */
SZrLspRange lsp_editor_range_from_offsets(const TZrChar *content,
                                          TZrSize contentLength,
                                          TZrSize startOffset,
                                          TZrSize endOffset);
/** @brief 追加原生 TextEdit 供多种 code action 使用；result 由 FreeTextEdits 回收。 */
TZrBool lsp_editor_append_text_edit(SZrState *state,
                                    SZrArray *result,
                                    SZrLspRange range,
                                    const TZrChar *newText,
                                    TZrSize newTextLength);
#endif
