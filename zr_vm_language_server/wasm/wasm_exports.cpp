//
// C ABI 导出由此文件实现，浏览器 worker 经 Emscripten ccall 调用。
//

#include "wasm_diagnostic_json.h"

// 在 C++ 模式下，用 extern "C" 包装 C 头文件以避免冲突
#ifdef __cplusplus
extern "C" {
// 定义宏来避免 C++ 关键字冲突
#define class class_
#endif

#include "wasm_exports.h"
#include "zr_vm_core/state.h"
#include "zr_vm_core/global.h"
#include "zr_vm_core/string.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/array.h"
#include "zr_vm_core/hash_set.h"
#include "zr_vm_core/value.h"
#include "zr_vm_parser/location.h"

// 包含 LSP 接口头文件（必须在 extern "C" 块内）
#include "zr_vm_language_server/lsp_interface.h"
#include "zr_vm_language_server/lsp_diagnostic_store.h"
#include "interface/lsp_interface_internal.h"
#include "project/lsp_project_internal.h"

#ifdef __cplusplus
#undef class
}
#endif

#include "cJSON/cJSON.h"
#include "wasm_response.h"

#include <string.h>
#include <stdlib.h>
#include <stddef.h>

#ifdef ZR_WASM_BUILD

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

/* 单个 WASM 模块实例的 VM 状态；多个 LSP context 共用它，worker 退出时由模块寿命回收。 */
static SZrGlobalState *g_wasm_global = ZR_NULL;
static SZrState *g_wasm_state = ZR_NULL;

/* VM 原生分配回调衔接线性内存；wasm_malloc 与 VM 内部申请都通过它落到 libc。 */
static TZrPtr wasm_allocator(TZrPtr userData, TZrPtr pointer, TZrSize originalSize, TZrSize newSize, TZrInt64 flag) {
    ZR_UNUSED_PARAMETER(userData);
    ZR_UNUSED_PARAMETER(originalSize);
    ZR_UNUSED_PARAMETER(flag);
    
    if (newSize == 0) {
        // 释放内存
        if (pointer != ZR_NULL) {
            free(pointer);
        }
        return ZR_NULL;
    }
    
    if (pointer == ZR_NULL) {
        // 分配新内存
        return malloc(newSize);
    } else {
        // 重新分配内存
        return realloc(pointer, newSize);
    }
}

/* context 创建及显式申请的惰性入口；首次初始化同时取得主线程 state。 */
static void init_wasm_state(void) {
    if (g_wasm_global == ZR_NULL) {
        // 使用 WASM 分配器和回调创建全局状态
        SZrCallbackGlobal callbacks = {0};
        g_wasm_global = ZrCore_GlobalState_New(wasm_allocator, ZR_NULL, 0, &callbacks);
        if (g_wasm_global != ZR_NULL) {
            g_wasm_state = g_wasm_global->mainThreadState;
            // 初始化注册表
            if (g_wasm_state != ZR_NULL) {
                ZrCore_GlobalState_InitRegistry(g_wasm_state, g_wasm_global);
            }
        }
    }
}

/* 各 LSP 响应共享标准零基位置投影，坐标语义由 native 查询决定。 */
static cJSON* serialize_lsp_position(SZrLspPosition pos) {
    cJSON *json = cJSON_CreateObject();
    if (json != ZR_NULL) {
        cJSON_AddNumberToObject(json, ZR_LSP_FIELD_LINE, pos.line);
        cJSON_AddNumberToObject(json, ZR_LSP_FIELD_CHARACTER, pos.character);
    }
    return json;
}

/* 位置对组成范围，供导航、诊断、编辑和悬停共用。
 * BUG: 子节点或 cJSON_AddItemToObject 失败时仍返回部分 range；
 * 定义、编辑等公开导出会经 SuccessResponse 把缺字段对象报告为成功。 */
static cJSON* serialize_lsp_range(SZrLspRange range) {
    cJSON *json = cJSON_CreateObject();
    if (json != ZR_NULL) {
        cJSON *start = serialize_lsp_position(range.start);
        cJSON *end = serialize_lsp_position(range.end);
        cJSON_AddItemToObject(json, ZR_LSP_FIELD_START, start);
        cJSON_AddItemToObject(json, ZR_LSP_FIELD_END, end);
    }
    return json;
}

/* 将 GC 字符串暂时复制给 cJSON，调用者须用 free_cstr 释放，不能保存跨请求指针。 */
static const char* string_to_cstr(SZrState *state, SZrString *str) {
    if (str == ZR_NULL || state == ZR_NULL) {
        return ZR_NULL;
    }
    
    TZrNativeString nativeStr;
    TZrSize len;
    if (str->shortStringLength < ZR_VM_LONG_STRING_FLAG) {
        nativeStr = ZrCore_String_GetNativeStringShort(str);
        len = str->shortStringLength;
    } else {
        nativeStr = ZrCore_String_GetNativeString(str);
        len = str->longStringLength;
    }
    
    // 分配内存并复制字符串
    TZrChar *cstr = (TZrChar *)ZrCore_Memory_RawMalloc(state->global, (len + 1) * sizeof(TZrChar));
    if (cstr != ZR_NULL) {
        memcpy(cstr, nativeStr, len * sizeof(TZrChar));
        cstr[len] = '\0';
    }
    return cstr;
}

/* TODO: 当前依据 strlen 推回原分配大小；若可传入内嵌 NUL 的 VM 字符串，
 * 需核对宿主分配器是否依赖 exact originalSize，并改为保存显式长度。 */
static void free_cstr(SZrState *state, const char *cstr) {
    TZrSize length;
    if (state == ZR_NULL || cstr == ZR_NULL) {
        return;
    }

    length = strlen(cstr) + 1;
    ZrCore_Memory_RawFree(state->global, (void*)cstr, length);
}

/* ccall 的临时 UTF-8 输入在返回后失效，故先交 VM 建立自持有字符串。
 * BUG: ABI 未拒绝负长度，强转为 TZrSize 后使 hash/string 构造越界读取调用方缓冲区；
 * 所有公开导出均从这个入口接收显式长度，C 调用者可传入 -1。 */
static SZrString* cstr_to_string(SZrState *state, const char *cstr, int len) {
    if (state == ZR_NULL || cstr == ZR_NULL) {
        return ZR_NULL;
    }
    return ZrCore_String_Create(state, (TZrNativeString)cstr, (TZrSize)len);
}

/* 将语义补全包装成浏览器 LSP 项；源数组及元素由导出在返回前释放。 */
static cJSON* serialize_completions(SZrState *state, SZrArray *completions) {
    cJSON *json = cJSON_CreateArray();
    if (json == ZR_NULL || state == ZR_NULL || completions == ZR_NULL) {
        return json;
    }
    
    for (TZrSize i = 0; i < completions->length; i++) {
        SZrLspCompletionItem **itemPtr = (SZrLspCompletionItem **)ZrCore_Array_Get(completions, i);
        if (itemPtr != ZR_NULL && *itemPtr != ZR_NULL) {
            SZrLspCompletionItem *item = *itemPtr;
            cJSON *itemJson = cJSON_CreateObject();
            if (itemJson != ZR_NULL) {
                if (item->label != ZR_NULL) {
                    const char *labelStr = string_to_cstr(state, item->label);
                    if (labelStr != ZR_NULL) {
                        cJSON_AddStringToObject(itemJson, ZR_LSP_FIELD_LABEL, labelStr);
                        free_cstr(state, labelStr);
                    }
                }
                
                cJSON_AddNumberToObject(itemJson, ZR_LSP_FIELD_KIND, item->kind);
                
                if (item->detail != ZR_NULL) {
                    const char *detailStr = string_to_cstr(state, item->detail);
                    if (detailStr != ZR_NULL) {
                        cJSON_AddStringToObject(itemJson, ZR_LSP_FIELD_DETAIL, detailStr);
                        free_cstr(state, detailStr);
                    }
                }
                
                if (item->documentation != ZR_NULL) {
                    const char *docStr = string_to_cstr(state, item->documentation);
                    if (docStr != ZR_NULL) {
                        cJSON *docJson = cJSON_CreateObject();
                        cJSON_AddStringToObject(docJson, ZR_LSP_FIELD_KIND, ZR_LSP_MARKUP_KIND_MARKDOWN);
                        cJSON_AddStringToObject(docJson, ZR_LSP_FIELD_VALUE, docStr);
                        cJSON_AddItemToObject(itemJson, ZR_LSP_FIELD_DOCUMENTATION, docJson);
                        free_cstr(state, docStr);
                    }
                }
                
                if (item->insertText != ZR_NULL) {
                    const char *insertStr = string_to_cstr(state, item->insertText);
                    if (insertStr != ZR_NULL) {
                        cJSON_AddStringToObject(itemJson, ZR_LSP_FIELD_INSERT_TEXT, insertStr);
                        free_cstr(state, insertStr);
                    }
                }
                
                if (item->insertTextFormat != ZR_NULL) {
                    const char *formatStr = string_to_cstr(state, item->insertTextFormat);
                    if (formatStr != ZR_NULL) {
                        cJSON_AddStringToObject(itemJson, ZR_LSP_FIELD_INSERT_TEXT_FORMAT, formatStr);
                        free_cstr(state, formatStr);
                    }
                }
                
                cJSON_AddItemToArray(json, itemJson);
            }
        }
    }
    
    return json;
}

/* 定义、引用及重命名共用 location 投影，以保留 URI 与 range 的配对。 */
static cJSON* serialize_locations(SZrState *state, SZrArray *locations) {
    cJSON *json = cJSON_CreateArray();
    if (json == ZR_NULL || state == ZR_NULL || locations == ZR_NULL) {
        return json;
    }
    
    for (TZrSize i = 0; i < locations->length; i++) {
        SZrLspLocation **locPtr = (SZrLspLocation **)ZrCore_Array_Get(locations, i);
        if (locPtr != ZR_NULL && *locPtr != ZR_NULL) {
            SZrLspLocation *loc = *locPtr;
            cJSON *locJson = cJSON_CreateObject();
            if (locJson != ZR_NULL) {
                if (loc->uri != ZR_NULL) {
                    const char *uriStr = string_to_cstr(state, loc->uri);
                    if (uriStr != ZR_NULL) {
                        cJSON_AddStringToObject(locJson, ZR_LSP_FIELD_URI, uriStr);
                        free_cstr(state, uriStr);
                    }
                }
                
                cJSON *range = serialize_lsp_range(loc->range);
                cJSON_AddItemToObject(locJson, ZR_LSP_FIELD_RANGE, range);
                
                cJSON_AddItemToArray(json, locJson);
            }
        }
    }
    
    return json;
}

/* 原生诊断带嵌套数组；共享释放入口避免投影后只释放外层缓冲区。 */
static void free_lsp_diagnostic_array(SZrState *state, SZrArray *diagnostics) {
    if (state == ZR_NULL || diagnostics == ZR_NULL) {
        return;
    }
    ZrLanguageServer_Lsp_FreeDiagnostics(state, diagnostics);
}

/* native 的 delta 编码整数流原样传给 LSP，不在桥层重建 token 语义。 */
static cJSON* serialize_semantic_tokens(SZrArray *tokens) {
    cJSON *json = cJSON_CreateObject();
    cJSON *data = cJSON_CreateArray();

    if (json == ZR_NULL || data == ZR_NULL) {
        cJSON_Delete(json);
        cJSON_Delete(data);
        return ZR_NULL;
    }

    for (TZrSize i = 0; tokens != ZR_NULL && i < tokens->length; i++) {
        TZrUInt32 *valuePtr = (TZrUInt32 *)ZrCore_Array_Get(tokens, i);
        if (valuePtr != ZR_NULL) {
            cJSON_AddItemToArray(data, cJSON_CreateNumber((double)(*valuePtr)));
        }
    }

    cJSON_AddItemToObject(json, ZR_LSP_FIELD_DATA, data);
    return json;
}

/* 将普通 hover 的首个 Markdown 内容投影给标准 LSP 客户端。 */
static cJSON* serialize_hover(SZrState *state, SZrLspHover *hover) {
    cJSON *json = cJSON_CreateObject();
    const char *contentStr = ZR_NULL;
    if (json == ZR_NULL || state == ZR_NULL || hover == ZR_NULL) {
        return json;
    }
    
    cJSON *contents = cJSON_CreateObject();
    if (contents != ZR_NULL) {
        if (hover->contents.length > 0) {
            SZrString **strPtr = (SZrString **)ZrCore_Array_Get(&hover->contents, 0);
            if (strPtr != ZR_NULL && *strPtr != ZR_NULL) {
                contentStr = string_to_cstr(state, *strPtr);
            }
        }
        cJSON_AddStringToObject(contents, ZR_LSP_FIELD_KIND, ZR_LSP_MARKUP_KIND_MARKDOWN);
        cJSON_AddStringToObject(contents, ZR_LSP_FIELD_VALUE, contentStr != ZR_NULL ? contentStr : "");
        cJSON_AddItemToObject(json, ZR_LSP_FIELD_CONTENTS, contents);
    }
    
    cJSON *range = serialize_lsp_range(hover->range);
    cJSON_AddItemToObject(json, ZR_LSP_FIELD_RANGE, range);
    if (contentStr != ZR_NULL) {
        free_cstr(state, contentStr);
    }
    
    return json;
}

/* 文档与工作区符号共用 SymbolInformation 协议字段。 */
static cJSON* serialize_symbol_information(SZrState *state, SZrLspSymbolInformation *symbol) {
    cJSON *json = cJSON_CreateObject();
    cJSON *locationJson;
    if (json == ZR_NULL || state == ZR_NULL || symbol == ZR_NULL) {
        return json;
    }

    if (symbol->name != ZR_NULL) {
        const char *nameStr = string_to_cstr(state, symbol->name);
        if (nameStr != ZR_NULL) {
            cJSON_AddStringToObject(json, ZR_LSP_FIELD_NAME, nameStr);
            free_cstr(state, nameStr);
        }
    }

    cJSON_AddNumberToObject(json, ZR_LSP_FIELD_KIND, symbol->kind);

    if (symbol->containerName != ZR_NULL) {
        const char *containerStr = string_to_cstr(state, symbol->containerName);
        if (containerStr != ZR_NULL) {
            cJSON_AddStringToObject(json, ZR_LSP_FIELD_CONTAINER_NAME, containerStr);
            free_cstr(state, containerStr);
        }
    }

    locationJson = cJSON_CreateObject();
    if (locationJson != ZR_NULL) {
        if (symbol->location.uri != ZR_NULL) {
            const char *uriStr = string_to_cstr(state, symbol->location.uri);
            if (uriStr != ZR_NULL) {
                cJSON_AddStringToObject(locationJson, ZR_LSP_FIELD_URI, uriStr);
                free_cstr(state, uriStr);
            }
        }
        cJSON_AddItemToObject(locationJson, ZR_LSP_FIELD_RANGE, serialize_lsp_range(symbol->location.range));
        cJSON_AddItemToObject(json, ZR_LSP_FIELD_LOCATION, locationJson);
    }
    return json;
}

/* 查询结果的 native 指针数组由导出管理，此处只生成 JSON 快照。 */
static cJSON* serialize_symbol_array(SZrState *state, SZrArray *symbols) {
    cJSON *json = cJSON_CreateArray();
    if (json == ZR_NULL || state == ZR_NULL || symbols == ZR_NULL) {
        return json;
    }

    for (TZrSize i = 0; i < symbols->length; i++) {
        SZrLspSymbolInformation **symbolPtr = (SZrLspSymbolInformation **)ZrCore_Array_Get(symbols, i);
        if (symbolPtr != ZR_NULL && *symbolPtr != ZR_NULL) {
            cJSON_AddItemToArray(json, serialize_symbol_information(state, *symbolPtr));
        }
    }

    return json;
}

/* zr/richHover 保留 section role、label、value，供扩展结构化面板消费。 */
static cJSON* serialize_rich_hover(SZrState *state, SZrLspRichHover *hover) {
    cJSON *json = cJSON_CreateObject();
    cJSON *sections = cJSON_CreateArray();

    if (json == ZR_NULL || sections == ZR_NULL || state == ZR_NULL || hover == ZR_NULL) {
        cJSON_Delete(json);
        cJSON_Delete(sections);
        return ZR_NULL;
    }

    for (TZrSize i = 0; i < hover->sections.length; i++) {
        SZrLspRichHoverSection **sectionPtr =
            (SZrLspRichHoverSection **)ZrCore_Array_Get(&hover->sections, i);
        cJSON *sectionJson;
        const char *roleText;
        const char *labelText;
        const char *valueText;

        if (sectionPtr == ZR_NULL || *sectionPtr == ZR_NULL) {
            continue;
        }

        sectionJson = cJSON_CreateObject();
        if (sectionJson == ZR_NULL) {
            continue;
        }

        roleText = string_to_cstr(state, (*sectionPtr)->role);
        labelText = string_to_cstr(state, (*sectionPtr)->label);
        valueText = string_to_cstr(state, (*sectionPtr)->value);

        if (roleText != ZR_NULL) {
            cJSON_AddStringToObject(sectionJson, ZR_LSP_FIELD_ROLE, roleText);
        }
        if (labelText != ZR_NULL) {
            cJSON_AddStringToObject(sectionJson, ZR_LSP_FIELD_LABEL, labelText);
        }
        if (valueText != ZR_NULL) {
            cJSON_AddStringToObject(sectionJson, ZR_LSP_FIELD_VALUE, valueText);
        }

        if (roleText != ZR_NULL) {
            free_cstr(state, roleText);
        }
        if (labelText != ZR_NULL) {
            free_cstr(state, labelText);
        }
        if (valueText != ZR_NULL) {
            free_cstr(state, valueText);
        }

        cJSON_AddItemToArray(sections, sectionJson);
    }

    cJSON_AddItemToObject(json, ZR_LSP_FIELD_SECTIONS, sections);
    cJSON_AddItemToObject(json, ZR_LSP_FIELD_RANGE, serialize_lsp_range(hover->range));
    return json;
}

static cJSON *serialize_text_edits(SZrState *state, SZrArray *edits);

/* 单个内联提示的文案、位置和留白标志应属于同一 native 快照。 */
static cJSON* serialize_inlay_hint(SZrState *state, SZrLspInlayHint *hint) {
    cJSON *json = cJSON_CreateObject();
    const char *label = ZR_NULL;

    if (json == ZR_NULL || state == ZR_NULL || hint == ZR_NULL) {
        return json;
    }

    label = string_to_cstr(state, hint->label);
    cJSON_AddItemToObject(json, ZR_LSP_FIELD_POSITION, serialize_lsp_position(hint->position));
    cJSON_AddStringToObject(json, ZR_LSP_FIELD_LABEL, label != ZR_NULL ? label : "");
    cJSON_AddNumberToObject(json, ZR_LSP_FIELD_KIND, hint->kind);
    cJSON_AddBoolToObject(json, ZR_LSP_FIELD_PADDING_LEFT, hint->paddingLeft ? cJSON_True : cJSON_False);
    cJSON_AddBoolToObject(json, ZR_LSP_FIELD_PADDING_RIGHT, hint->paddingRight ? cJSON_True : cJSON_False);
    if (hint->textEdits.isValid && hint->textEdits.length > 0) {
        cJSON_AddItemToObject(json, ZR_LSP_FIELD_TEXT_EDITS, serialize_text_edits(state, &hint->textEdits));
    }
    free_cstr(state, label);
    return json;
}

/* 按 native 顺序投影范围查询得到的内联提示。 */
static cJSON* serialize_inlay_hints(SZrState *state, SZrArray *hints) {
    cJSON *json = cJSON_CreateArray();

    if (json == ZR_NULL || state == ZR_NULL || hints == ZR_NULL) {
        return json;
    }

    for (TZrSize i = 0; i < hints->length; i++) {
        SZrLspInlayHint **hintPtr = (SZrLspInlayHint **)ZrCore_Array_Get(hints, i);
        if (hintPtr != ZR_NULL && *hintPtr != ZR_NULL) {
            cJSON_AddItemToArray(json, serialize_inlay_hint(state, *hintPtr));
        }
    }

    return json;
}

/* 项目视图同时需要显示文案、来源类别与导航目标。 */
static cJSON* serialize_project_module_summary(SZrState *state, SZrLspProjectModuleSummary *summary) {
    cJSON *json = cJSON_CreateObject();
    const char *moduleName = ZR_NULL;
    const char *displayName = ZR_NULL;
    const char *description = ZR_NULL;
    const char *navigationUri = ZR_NULL;

    if (json == ZR_NULL || state == ZR_NULL || summary == ZR_NULL) {
        return json;
    }

    moduleName = string_to_cstr(state, summary->moduleName);
    displayName = string_to_cstr(state, summary->displayName);
    description = string_to_cstr(state, summary->description);
    navigationUri = string_to_cstr(state, summary->navigationUri);

    cJSON_AddNumberToObject(json, ZR_LSP_FIELD_SOURCE_KIND, summary->sourceKind);
    cJSON_AddBoolToObject(json, ZR_LSP_FIELD_IS_ENTRY, summary->isEntry ? cJSON_True : cJSON_False);
    cJSON_AddStringToObject(json, ZR_LSP_FIELD_MODULE_NAME, moduleName != ZR_NULL ? moduleName : "");
    cJSON_AddStringToObject(json, ZR_LSP_FIELD_DISPLAY_NAME, displayName != ZR_NULL ? displayName : "");
    cJSON_AddStringToObject(json, ZR_LSP_FIELD_DESCRIPTION, description != ZR_NULL ? description : "");
    cJSON_AddStringToObject(json, ZR_LSP_FIELD_NAVIGATION_URI, navigationUri != ZR_NULL ? navigationUri : "");
    cJSON_AddItemToObject(json, ZR_LSP_FIELD_RANGE, serialize_lsp_range(summary->range));

    free_cstr(state, moduleName);
    free_cstr(state, displayName);
    free_cstr(state, description);
    free_cstr(state, navigationUri);
    return json;
}

/* 项目模块列表在释放原生摘要之前变成独立 JSON 数据。 */
static cJSON* serialize_project_modules(SZrState *state, SZrArray *modules) {
    cJSON *json = cJSON_CreateArray();

    if (json == ZR_NULL || state == ZR_NULL || modules == ZR_NULL) {
        return json;
    }

    for (TZrSize i = 0; i < modules->length; i++) {
        SZrLspProjectModuleSummary **summaryPtr =
            (SZrLspProjectModuleSummary **)ZrCore_Array_Get(modules, i);
        if (summaryPtr != ZR_NULL && *summaryPtr != ZR_NULL) {
            cJSON_AddItemToArray(json, serialize_project_module_summary(state, *summaryPtr));
        }
    }

    return json;
}

/* 同符号高亮保留 range 与读写类型，供编辑器着色。 */
static cJSON* serialize_document_highlight(SZrLspDocumentHighlight *highlight) {
    cJSON *json = cJSON_CreateObject();
    if (json == ZR_NULL || highlight == ZR_NULL) {
        return json;
    }

    cJSON_AddItemToObject(json, ZR_LSP_FIELD_RANGE, serialize_lsp_range(highlight->range));
    cJSON_AddNumberToObject(json, ZR_LSP_FIELD_KIND, highlight->kind);
    return json;
}

/* 未命中时返回空数组，与普通文档高亮 LSP 查询一致。 */
static cJSON* serialize_highlights(SZrArray *highlights) {
    cJSON *json = cJSON_CreateArray();
    if (json == ZR_NULL || highlights == ZR_NULL) {
        return json;
    }

    for (TZrSize i = 0; i < highlights->length; i++) {
        SZrLspDocumentHighlight **highlightPtr =
            (SZrLspDocumentHighlight **)ZrCore_Array_Get(highlights, i);
        if (highlightPtr != ZR_NULL && *highlightPtr != ZR_NULL) {
            cJSON_AddItemToArray(json, serialize_document_highlight(*highlightPtr));
        }
    }

    return json;
}

/* 格式化及 CodeAction 共用编辑项投影；文本在 JSON 接管后释放临时副本。 */
static cJSON *serialize_text_edit(SZrState *state, const SZrLspTextEdit *edit) {
    cJSON *json;
    const char *newText;

    if (edit == ZR_NULL) {
        return cJSON_CreateNull();
    }

    json = cJSON_CreateObject();
    if (json == ZR_NULL) {
        return ZR_NULL;
    }

    cJSON_AddItemToObject(json, ZR_LSP_FIELD_RANGE, serialize_lsp_range(edit->range));
    newText = string_to_cstr(state, edit->newText);
    cJSON_AddStringToObject(json, ZR_LSP_FIELD_NEW_TEXT, newText != ZR_NULL ? newText : "");
    if (newText != ZR_NULL) {
        free_cstr(state, newText);
    }
    return json;
}

/* 原生编辑集合只借用，调用导出继续负责嵌套结果释放。 */
static cJSON *serialize_text_edits(SZrState *state, SZrArray *edits) {
    cJSON *json = cJSON_CreateArray();

    if (json == ZR_NULL || edits == ZR_NULL) {
        return json;
    }

    for (TZrSize i = 0; i < edits->length; i++) {
        SZrLspTextEdit **editPtr = (SZrLspTextEdit **)ZrCore_Array_Get(edits, i);
        if (editPtr != ZR_NULL && *editPtr != ZR_NULL) {
            cJSON_AddItemToArray(json, serialize_text_edit(state, *editPtr));
        }
    }

    return json;
}

/* 将当前文档的编辑放入 WorkspaceEdit.changes，以匹配浏览器 CodeAction 消费格式。 */
static cJSON *serialize_workspace_edit(SZrState *state, const char *uri, SZrArray *edits) {
    cJSON *json = cJSON_CreateObject();
    cJSON *changes = cJSON_CreateObject();

    if (json == ZR_NULL || changes == ZR_NULL) {
        cJSON_Delete(json);
        cJSON_Delete(changes);
        return ZR_NULL;
    }

    cJSON_AddItemToObject(changes, uri != ZR_NULL ? uri : "", serialize_text_edits(state, edits));
    cJSON_AddItemToObject(json, ZR_LSP_FIELD_CHANGES, changes);
    return json;
}

/* action 文案与同 URI 的 WorkspaceEdit 一起投影，避免脱离触发文档。 */
static cJSON *serialize_code_action(SZrState *state, const char *uri, const SZrLspCodeAction *action) {
    cJSON *json;
    const char *titleText;
    const char *kindText;

    if (action == ZR_NULL) {
        return cJSON_CreateNull();
    }

    json = cJSON_CreateObject();
    if (json == ZR_NULL) {
        return ZR_NULL;
    }

    titleText = string_to_cstr(state, action->title);
    kindText = string_to_cstr(state, action->kind);
    cJSON_AddStringToObject(json, ZR_LSP_FIELD_TITLE, titleText != ZR_NULL ? titleText : "");
    if (kindText != ZR_NULL) {
        cJSON_AddStringToObject(json, ZR_LSP_FIELD_KIND, kindText);
    }
    cJSON_AddBoolToObject(json, ZR_LSP_FIELD_IS_PREFERRED, action->isPreferred ? 1 : 0);
    cJSON_AddItemToObject(json,
                          ZR_LSP_FIELD_EDIT,
                          serialize_workspace_edit(state, uri, (SZrArray *)&action->edits));

    if (titleText != ZR_NULL) {
        free_cstr(state, titleText);
    }
    if (kindText != ZR_NULL) {
        free_cstr(state, kindText);
    }
    return json;
}

/* 所有 action 借用 native 结果，完成序列化后由 FreeCodeActions 回收。 */
static cJSON *serialize_code_actions(SZrState *state, const char *uri, SZrArray *actions) {
    cJSON *json = cJSON_CreateArray();

    if (json == ZR_NULL || actions == ZR_NULL) {
        return json;
    }

    for (TZrSize i = 0; i < actions->length; i++) {
        SZrLspCodeAction **actionPtr = (SZrLspCodeAction **)ZrCore_Array_Get(actions, i);
        if (actionPtr != ZR_NULL && *actionPtr != ZR_NULL) {
            cJSON_AddItemToArray(json, serialize_code_action(state, uri, *actionPtr));
        }
    }

    return json;
}

/* 折叠范围可含分类；只将有值的类别发给 LSP 客户端。 */
static cJSON *serialize_folding_range(SZrState *state, const SZrLspFoldingRange *range) {
    cJSON *json;
    const char *kindText;

    if (range == ZR_NULL) {
        return cJSON_CreateNull();
    }

    json = cJSON_CreateObject();
    if (json == ZR_NULL) {
        return ZR_NULL;
    }

    cJSON_AddNumberToObject(json, ZR_LSP_FIELD_START_LINE, range->startLine);
    cJSON_AddNumberToObject(json, ZR_LSP_FIELD_START_CHARACTER, range->startCharacter);
    cJSON_AddNumberToObject(json, ZR_LSP_FIELD_END_LINE, range->endLine);
    cJSON_AddNumberToObject(json, ZR_LSP_FIELD_END_CHARACTER, range->endCharacter);
    kindText = string_to_cstr(state, range->kind);
    if (kindText != ZR_NULL) {
        cJSON_AddStringToObject(json, ZR_LSP_FIELD_KIND, kindText);
        free_cstr(state, kindText);
    }
    return json;
}

/* 保留 native 返回顺序，编辑器自行决定可见折叠状态。 */
static cJSON *serialize_folding_ranges(SZrState *state, SZrArray *ranges) {
    cJSON *json = cJSON_CreateArray();

    if (json == ZR_NULL || ranges == ZR_NULL) {
        return json;
    }

    for (TZrSize i = 0; i < ranges->length; i++) {
        SZrLspFoldingRange **rangePtr = (SZrLspFoldingRange **)ZrCore_Array_Get(ranges, i);
        if (rangePtr != ZR_NULL && *rangePtr != ZR_NULL) {
            cJSON_AddItemToArray(json, serialize_folding_range(state, *rangePtr));
        }
    }

    return json;
}

/* 单位置的父范围链用于编辑器逐级扩大选择，不借用结果之外的父指针。 */
static cJSON *serialize_selection_range(const SZrLspSelectionRange *range) {
    cJSON *json;

    if (range == ZR_NULL) {
        return cJSON_CreateNull();
    }

    json = cJSON_CreateObject();
    if (json == ZR_NULL) {
        return ZR_NULL;
    }

    cJSON_AddItemToObject(json, ZR_LSP_FIELD_RANGE, serialize_lsp_range(range->range));
    if (range->hasParent) {
        cJSON *parent = cJSON_CreateObject();
        if (parent != ZR_NULL) {
            cJSON_AddItemToObject(parent, ZR_LSP_FIELD_RANGE, serialize_lsp_range(range->parentRange));
            if (range->hasGrandParent) {
                cJSON *grandParent = cJSON_CreateObject();
                if (grandParent != ZR_NULL) {
                    cJSON_AddItemToObject(grandParent,
                                          ZR_LSP_FIELD_RANGE,
                                          serialize_lsp_range(range->grandParentRange));
                    cJSON_AddItemToObject(parent, ZR_LSP_FIELD_PARENT, grandParent);
                }
            }
            cJSON_AddItemToObject(json, ZR_LSP_FIELD_PARENT, parent);
        }
    }
    return json;
}

/* 即使只查询一个位置，也维持 LSP SelectionRange[] 的外层数组协议。 */
static cJSON *serialize_selection_ranges(SZrArray *ranges) {
    cJSON *json = cJSON_CreateArray();

    if (json == ZR_NULL || ranges == ZR_NULL) {
        return json;
    }

    for (TZrSize i = 0; i < ranges->length; i++) {
        SZrLspSelectionRange **rangePtr = (SZrLspSelectionRange **)ZrCore_Array_Get(ranges, i);
        if (rangePtr != ZR_NULL && *rangePtr != ZR_NULL) {
            cJSON_AddItemToArray(json, serialize_selection_range(*rangePtr));
        }
    }

    return json;
}

/* 链接目标与提示从 GC 字符串复制，返回后不再依赖 native link。 */
static cJSON *serialize_document_link(SZrState *state, const SZrLspDocumentLink *link) {
    cJSON *json;
    const char *targetText;
    const char *tooltipText;

    if (link == ZR_NULL) {
        return cJSON_CreateNull();
    }

    json = cJSON_CreateObject();
    if (json == ZR_NULL) {
        return ZR_NULL;
    }

    cJSON_AddItemToObject(json, ZR_LSP_FIELD_RANGE, serialize_lsp_range(link->range));
    targetText = string_to_cstr(state, link->target);
    tooltipText = string_to_cstr(state, link->tooltip);
    if (targetText != ZR_NULL) {
        cJSON_AddStringToObject(json, ZR_LSP_FIELD_TARGET, targetText);
    }
    if (tooltipText != ZR_NULL) {
        cJSON_AddStringToObject(json, ZR_LSP_FIELD_TOOLTIP, tooltipText);
    }
    if (targetText != ZR_NULL) {
        free_cstr(state, targetText);
    }
    if (tooltipText != ZR_NULL) {
        free_cstr(state, tooltipText);
    }
    return json;
}

/* 文档链接数组的所有权仍由 GetDocumentLinks 导出持有。 */
static cJSON *serialize_document_links(SZrState *state, SZrArray *links) {
    cJSON *json = cJSON_CreateArray();

    if (json == ZR_NULL || links == ZR_NULL) {
        return json;
    }

    for (TZrSize i = 0; i < links->length; i++) {
        SZrLspDocumentLink **linkPtr = (SZrLspDocumentLink **)ZrCore_Array_Get(links, i);
        if (linkPtr != ZR_NULL && *linkPtr != ZR_NULL) {
            cJSON_AddItemToArray(json, serialize_document_link(state, *linkPtr));
        }
    }

    return json;
}

/* 命令标题、标识及可选位置参数配成单个 CodeLens，供扩展命令路由。 */
static cJSON *serialize_code_lens(SZrState *state, const SZrLspCodeLens *lens) {
    cJSON *json;
    cJSON *command;
    cJSON *arguments;
    const char *titleText;
    const char *commandText;
    const char *argumentText;

    if (lens == ZR_NULL) {
        return cJSON_CreateNull();
    }

    json = cJSON_CreateObject();
    command = cJSON_CreateObject();
    arguments = cJSON_CreateArray();
    if (json == ZR_NULL || command == ZR_NULL || arguments == ZR_NULL) {
        cJSON_Delete(json);
        cJSON_Delete(command);
        cJSON_Delete(arguments);
        return ZR_NULL;
    }

    titleText = string_to_cstr(state, lens->commandTitle);
    commandText = string_to_cstr(state, lens->command);
    argumentText = string_to_cstr(state, lens->argument);
    cJSON_AddItemToObject(json, ZR_LSP_FIELD_RANGE, serialize_lsp_range(lens->range));
    cJSON_AddStringToObject(command, ZR_LSP_FIELD_TITLE, titleText != ZR_NULL ? titleText : "");
    cJSON_AddStringToObject(command, ZR_LSP_FIELD_COMMAND, commandText != ZR_NULL ? commandText : "");
    if (argumentText != ZR_NULL) {
        cJSON_AddItemToArray(arguments, cJSON_CreateString(argumentText));
    }
    if (lens->hasPositionArgument) {
        cJSON_AddItemToArray(arguments, serialize_lsp_position(lens->positionArgument));
    }
    cJSON_AddItemToObject(command, ZR_LSP_FIELD_ARGUMENTS, arguments);
    cJSON_AddItemToObject(json, ZR_LSP_FIELD_COMMAND, command);

    if (titleText != ZR_NULL) {
        free_cstr(state, titleText);
    }
    if (commandText != ZR_NULL) {
        free_cstr(state, commandText);
    }
    if (argumentText != ZR_NULL) {
        free_cstr(state, argumentText);
    }
    return json;
}

/* 将 native lens 集合投影成独立 JSON 数组后再释放结果。 */
static cJSON *serialize_code_lenses(SZrState *state, SZrArray *lenses) {
    cJSON *json = cJSON_CreateArray();

    if (json == ZR_NULL || lenses == ZR_NULL) {
        return json;
    }

    for (TZrSize i = 0; i < lenses->length; i++) {
        SZrLspCodeLens **lensPtr = (SZrLspCodeLens **)ZrCore_Array_Get(lenses, i);
        if (lensPtr != ZR_NULL && *lensPtr != ZR_NULL) {
            cJSON_AddItemToArray(json, serialize_code_lens(state, *lensPtr));
        }
    }

    return json;
}

/* didClose 意图撤掉 parser 缓存和 URI 对应 analyzer，避免之后查询旧文档快照。
 * BUG: parser RemoveFile 会回退匹配等价 URI，但这里的 analyzer map 只做直接查找；
 * 同一路径的 URI 别名关闭时，旧 analyzer 未移除，且未像 Lsp_RemoveAnalyzer 一样清理语义快照缓存。 */
static void remove_document_state(SZrLspContext *context, SZrString *uri) {
    SZrTypeValue key;
    SZrHashKeyValuePair *pair;

    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return;
    }

    if (context->parser != ZR_NULL) {
        ZrLanguageServer_IncrementalParser_RemoveFile(g_wasm_state, context->parser, uri);
    }

    ZrCore_Value_InitAsRawObject(g_wasm_state, &key, &uri->super);
    pair = ZrCore_HashSet_Find(g_wasm_state, &context->uriToAnalyzerMap, &key);
    if (pair != ZR_NULL && pair->value.type == ZR_VALUE_TYPE_NATIVE_POINTER) {
        SZrSemanticAnalyzer *analyzer = (SZrSemanticAnalyzer *)pair->value.value.nativeObject.nativePointer;
        if (analyzer != ZR_NULL) {
            ZrLanguageServer_SemanticAnalyzer_Free(g_wasm_state, analyzer);
        }
    }

    ZrCore_HashSet_Remove(g_wasm_state, &context->uriToAnalyzerMap, &key);
}

/* C ABI 链接名与 CMake EXPORTED_FUNCTIONS_JSON 一致，由 worker 的 ccall 按名调用。 */

extern "C" {

/* 显式分配入口与 VM 共用 allocator，调用方随后通过 wasm_free 归还线性内存。 */
#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
void* wasm_malloc(size_t size) {
    if (g_wasm_global == ZR_NULL) {
        init_wasm_state();
    }
    if (g_wasm_global != ZR_NULL) {
        return ZrCore_Memory_RawMalloc(g_wasm_global, (TZrSize)size);
    }
    return ZR_NULL;
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* ABI 调用方可用此入口归还响应；当前 bridge 在解码后用 Emscripten _free，同属 libc 堆。 */
void wasm_free(void* ptr) {
    if (ptr != ZR_NULL) {
        free(ptr);
    }
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* worker initialize 建立上下文；失败以零指针告知桥层。 */
void* wasm_ZrLspContextNew(void) {
    init_wasm_state();
    if (g_wasm_state == ZR_NULL) {
        return ZR_NULL;
    }
    SZrLspContext *context = ZrLanguageServer_LspContext_New(g_wasm_state);
    return (void*)context;
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* worker shutdown 后不可再使用该 context，模块级 VM 状态仍由 WASM 实例持有。 */
void wasm_ZrLspContextFree(void* context) {
    if (g_wasm_state != ZR_NULL && context != ZR_NULL) {
        ZrLanguageServer_LspContext_Free(g_wasm_state, (SZrLspContext*)context);
    }
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* document-sync 排队后的完整快照进入 native，只有接受版本后才报告 updated。
 * BUG: contentLen 未检查非负值，强转为 TZrSize 后负值可令 native 越界读取。
 * TODO: version 的负值也被转为无符号，需确认文档版本比较的失败语义。 */
const char* wasm_ZrLspUpdateDocument(void* context, const char* uri, int uriLen, 
                                const char* content, int contentLen, int version) {
    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL || content == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }
    
    SZrString *uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }
    
    TZrBool result = ZrLanguageServer_Lsp_UpdateDocument(g_wasm_state, (SZrLspContext*)context, 
                                        uriStr, content, (TZrSize)contentLen, (TZrSize)version);
    /* BUG: updated 字段添加失败未检查，SuccessResponse 可返回缺字段的成功封装。 */
    if (result) {
        cJSON *json = cJSON_CreateObject();
        cJSON_AddBoolToObject(json, "updated", cJSON_True);
        return ZrLanguageServer_Wasm_SuccessResponse(json);
    } else {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to update document");
    }
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* A negative length clears the configuration. Empty JSON is an error, not removal. */
const char* wasm_ZrLspSetLintConfig(void* context, const char* uri, int uriLen, const char* json, int size) {
    if (!g_wasm_state || !context || !uri || uriLen <= 0 || !json || size < -1) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid lint config");
    }
    SZrString *key = cstr_to_string(g_wasm_state, uri, uriLen);
    SZrFileVersion *file = key ? ZrLanguageServer_IncrementalParser_GetFileVersion(
            ((SZrLspContext*)context)->parser, key) : nullptr;
    if (!file) return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Unknown document");
    file->hasClientLintConfig = size >= 0 ? ZR_TRUE : ZR_FALSE;
    file->clientLintError = size >= 0 ? ZrLint_ParseConfig(json, (TZrSize)size, &file->clientLintConfig) : nullptr;
    return ZrLanguageServer_Wasm_SuccessResponse(cJSON_CreateTrue());
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* didClose 对同 URI 的请求排队后执行，移除 parser 与语义分析状态。 */
const char* wasm_ZrLspCloseDocument(void* context, const char* uri, int uriLen) {
    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }

    SZrString *uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }

    remove_document_state((SZrLspContext*)context, uriStr);
    /* BUG: closed 字段添加失败未检查，SuccessResponse 可返回缺字段的成功封装。 */
    cJSON *json = cJSON_CreateObject();
    cJSON_AddBoolToObject(json, "closed", cJSON_True);
    return ZrLanguageServer_Wasm_SuccessResponse(json);
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 保留原始诊断数组供直接消费；常规 worker 使用带 resultId 的报告。 */
const char* wasm_ZrLspGetDiagnostics(void* context, const char* uri, int uriLen) {
    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }
    
    SZrString *uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }
    
    SZrArray diagnostics;
    ZrCore_Array_Init(g_wasm_state, &diagnostics, sizeof(SZrLspDiagnostic*), ZR_LSP_ARRAY_INITIAL_CAPACITY);
    
    TZrBool result = ZrLanguageServer_Lsp_GetDiagnostics(g_wasm_state, (SZrLspContext*)context, uriStr, &diagnostics);
    
    if (result) {
        cJSON *data = ZrLanguageServer_Wasm_SerializeDiagnostics(
                g_wasm_state,
                &diagnostics,
                uriStr);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);
        free_lsp_diagnostic_array(g_wasm_state, &diagnostics);
        
        return jsonStr;
    } else {
        ZrCore_Array_Free(g_wasm_state, &diagnostics);
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to get diagnostics");
    }
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 将光标语义查询投影成补全项，并在形成 JSON 后回收 native 数组。 */
const char* wasm_ZrLspGetCompletion(void* context, const char* uri, int uriLen,
                               int line, int character) {
    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }
    
    SZrString *uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }
    
    SZrLspPosition position;
    position.line = line;
    position.character = character;
    
    SZrArray completions;
    ZrCore_Array_Init(g_wasm_state, &completions, sizeof(SZrLspCompletionItem*), ZR_LSP_ARRAY_INITIAL_CAPACITY);
    
    TZrBool result = ZrLanguageServer_Lsp_GetCompletion(g_wasm_state, (SZrLspContext*)context, 
                                      uriStr, position, &completions);
    
    if (result) {
        cJSON *data = serialize_completions(g_wasm_state, &completions);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);
        
        // 清理
        for (TZrSize i = 0; i < completions.length; i++) {
            SZrLspCompletionItem **itemPtr = (SZrLspCompletionItem **)ZrCore_Array_Get(&completions, i);
            if (itemPtr != ZR_NULL && *itemPtr != ZR_NULL) {
                ZrCore_Memory_RawFree(g_wasm_state->global, *itemPtr, sizeof(SZrLspCompletionItem));
            }
        }
        ZrCore_Array_Free(g_wasm_state, &completions);
        
        return jsonStr;
    } else {
        ZrCore_Array_Free(g_wasm_state, &completions);
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to get completion");
    }
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 无悬停内容是成功 null；只有有效对象才进入 Markdown 投影。 */
const char* wasm_ZrLspGetHover(void* context, const char* uri, int uriLen,
                          int line, int character) {
    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }
    
    SZrString *uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }
    
    SZrLspPosition position;
    position.line = line;
    position.character = character;
    
    SZrLspHover *hover = ZR_NULL;
    TZrBool result = ZrLanguageServer_Lsp_GetHover(g_wasm_state, (SZrLspContext*)context, 
                                 uriStr, position, &hover);
    
    if (result && hover != ZR_NULL) {
        cJSON *data = serialize_hover(g_wasm_state, hover);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);
        
        // 清理
        ZrCore_Array_Free(g_wasm_state, &hover->contents);
        ZrCore_Memory_RawFree(g_wasm_state->global, hover, sizeof(SZrLspHover));
        
        return jsonStr;
    } else {
        /* The legacy boolean API uses false for no match, as in stdio_navigation.c. */
        return ZrLanguageServer_Wasm_SuccessResponse(cJSON_CreateNull());
    }
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 无定义的光标返回成功空数组，与 stdio 导航处理器对齐。 */
const char* wasm_ZrLspGetDefinition(void* context, const char* uri, int uriLen,
                               int line, int character) {
    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }
    
    SZrString *uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }
    
    SZrLspPosition position;
    position.line = line;
    position.character = character;
    
    SZrArray locations;
    ZrCore_Array_Init(g_wasm_state, &locations, sizeof(SZrLspLocation*), 1);
    
    TZrBool result = ZrLanguageServer_Lsp_GetDefinition(g_wasm_state, (SZrLspContext*)context, 
                                      uriStr, position, &locations);
    
    if (result) {
        cJSON *data = serialize_locations(g_wasm_state, &locations);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);
        
        // 清理
        for (TZrSize i = 0; i < locations.length; i++) {
            SZrLspLocation **locPtr = (SZrLspLocation **)ZrCore_Array_Get(&locations, i);
            if (locPtr != ZR_NULL && *locPtr != ZR_NULL) {
                ZrCore_Memory_RawFree(g_wasm_state->global, *locPtr, sizeof(SZrLspLocation));
            }
        }
        ZrCore_Array_Free(g_wasm_state, &locations);
        
        return jsonStr;
    } else {
        ZrCore_Array_Free(g_wasm_state, &locations);
        // A missing symbol is a valid LSP result. Keep the WASM envelope
        // consistent with the stdio handler, which returns an empty array.
        return ZrLanguageServer_Wasm_SuccessResponse(cJSON_CreateArray());
    }
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 引用查询把是否计入声明透传给 native，结果位置需在退出前复制到 JSON。 */
const char* wasm_ZrLspFindReferences(void* context, const char* uri, int uriLen,
                               int line, int character, int includeDeclaration) {
    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }
    
    SZrString *uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }
    
    SZrLspPosition position;
    position.line = line;
    position.character = character;
    
    SZrArray locations;
    ZrCore_Array_Init(g_wasm_state, &locations, sizeof(SZrLspLocation*), ZR_LSP_ARRAY_INITIAL_CAPACITY);
    
    TZrBool result = ZrLanguageServer_Lsp_FindReferences(g_wasm_state, (SZrLspContext*)context, 
                                      uriStr, position, includeDeclaration != 0, &locations);
    
    if (result) {
        cJSON *data = serialize_locations(g_wasm_state, &locations);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);
        
        // 清理
        for (TZrSize i = 0; i < locations.length; i++) {
            SZrLspLocation **locPtr = (SZrLspLocation **)ZrCore_Array_Get(&locations, i);
            if (locPtr != ZR_NULL && *locPtr != ZR_NULL) {
                ZrCore_Memory_RawFree(g_wasm_state->global, *locPtr, sizeof(SZrLspLocation));
            }
        }
        ZrCore_Array_Free(g_wasm_state, &locations);
        
        return jsonStr;
    } else {
        ZrCore_Array_Free(g_wasm_state, &locations);
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to find references");
    }
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 重命名请求的两个 UTF-8 输入都交由 VM 建立持久字符串后执行语义查询。 */
const char* wasm_ZrLspRename(void* context, const char* uri, int uriLen,
                        int line, int character, const char* newName, int newNameLen) {
    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL || newName == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }
    
    SZrString *uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    SZrString *newNameStr = cstr_to_string(g_wasm_state, newName, newNameLen);
    
    if (uriStr == ZR_NULL || newNameStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create string");
    }
    
    SZrLspPosition position;
    position.line = line;
    position.character = character;
    
    SZrArray locations;
    ZrCore_Array_Init(g_wasm_state, &locations, sizeof(SZrLspLocation*), ZR_LSP_ARRAY_INITIAL_CAPACITY);
    
    TZrBool result = ZrLanguageServer_Lsp_Rename(g_wasm_state, (SZrLspContext*)context, 
                              uriStr, position, newNameStr, &locations);
    
    if (result) {
        cJSON *data = serialize_locations(g_wasm_state, &locations);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);
        
        // 清理
        for (TZrSize i = 0; i < locations.length; i++) {
            SZrLspLocation **locPtr = (SZrLspLocation **)ZrCore_Array_Get(&locations, i);
            if (locPtr != ZR_NULL && *locPtr != ZR_NULL) {
                ZrCore_Memory_RawFree(g_wasm_state->global, *locPtr, sizeof(SZrLspLocation));
            }
        }
        ZrCore_Array_Free(g_wasm_state, &locations);
        
        return jsonStr;
    } else {
        ZrCore_Array_Free(g_wasm_state, &locations);
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to rename");
    }
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 文档符号结果使用 SymbolInformation 形状以兼容 worker 注册能力。 */
const char* wasm_ZrLspGetDocumentSymbols(void* context, const char* uri, int uriLen) {
    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }

    SZrString *uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }

    SZrArray symbols;
    ZrCore_Array_Init(g_wasm_state, &symbols, sizeof(SZrLspSymbolInformation*), ZR_LSP_ARRAY_INITIAL_CAPACITY);

    if (ZrLanguageServer_Lsp_GetDocumentSymbols(g_wasm_state, (SZrLspContext*)context, uriStr, &symbols)) {
        cJSON *data = serialize_symbol_array(g_wasm_state, &symbols);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);

        for (TZrSize i = 0; i < symbols.length; i++) {
            SZrLspSymbolInformation **symbolPtr =
                (SZrLspSymbolInformation **)ZrCore_Array_Get(&symbols, i);
            if (symbolPtr != ZR_NULL && *symbolPtr != ZR_NULL) {
                ZrCore_Memory_RawFree(g_wasm_state->global, *symbolPtr, sizeof(SZrLspSymbolInformation));
            }
        }
        ZrCore_Array_Free(g_wasm_state, &symbols);
        return jsonStr;
    }

    ZrCore_Array_Free(g_wasm_state, &symbols);
    return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to get document symbols");
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 诊断报告的 resultId 与 native store 共源；未收录文档按空报告而非 RPC 失败处理。 */
const char* wasm_ZrLspGetDiagnosticReport(void* context, const char* uri, int uriLen) {
    SZrString *uriStr;
    SZrArray diagnostics;
    char resultId[192];
    cJSON *report;

    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }
    uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }
    ZrCore_Array_Init(g_wasm_state, &diagnostics, sizeof(SZrLspDiagnostic *), ZR_LSP_ARRAY_INITIAL_CAPACITY);
    if (!ZrLanguageServer_Lsp_GetDiagnostics(g_wasm_state,
                                              (SZrLspContext *)context,
                                              uriStr,
                                              &diagnostics)) {
        // A document that is not part of the WASM snapshot (for example an
        // editor-only projection) has no diagnostics, rather than an RPC
        // failure. Match the native handler's empty report behavior.
        report = cJSON_CreateObject();
        if (report == ZR_NULL ||
            cJSON_AddStringToObject(report, "resultId", "") == ZR_NULL ||
            cJSON_AddItemToObject(report, "items", cJSON_CreateArray()) == 0) {
            cJSON_Delete(report);
            free_lsp_diagnostic_array(g_wasm_state, &diagnostics);
            return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Out of memory");
        }
        free_lsp_diagnostic_array(g_wasm_state, &diagnostics);
        return ZrLanguageServer_Wasm_SuccessResponse(report);
    }
    if (!ZrLanguageServer_LspDiagnosticStore_BuildResultId(
                g_wasm_state,
                (SZrLspContext *)context,
                uriStr,
                &diagnostics,
                resultId,
                sizeof(resultId))) {
        free_lsp_diagnostic_array(g_wasm_state, &diagnostics);
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to get diagnostic report");
    }
    report = cJSON_CreateObject();
    if (report != ZR_NULL) { /* BUG: resultId/items 添加失败仍会包装成缺字段成功响应。 */
        cJSON_AddStringToObject(report, "resultId", resultId);
        cJSON_AddItemToObject(
                report,
                "items",
                ZrLanguageServer_Wasm_SerializeDiagnostics(
                        g_wasm_state,
                        &diagnostics,
                        uriStr));
    }
    free_lsp_diagnostic_array(g_wasm_state, &diagnostics);
    return report != ZR_NULL ? ZrLanguageServer_Wasm_SuccessResponse(report) : ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Out of memory");
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 工作区诊断枚举每个文档的同一 store，并在失败时拒绝返回部分成功数组。 */
const char* wasm_ZrLspGetWorkspaceDiagnosticReports(void* context) {
    SZrArray uris = {0};
    cJSON *result;

    if (g_wasm_state == ZR_NULL || context == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }

    ZrCore_Array_Init(g_wasm_state, &uris, sizeof(SZrString *), ZR_LSP_ARRAY_INITIAL_CAPACITY);
    if (!ZrLanguageServer_LspProject_CollectDiagnosticDocumentUris(g_wasm_state,
                                                                    (SZrLspContext *)context,
                                                                    &uris)) {
        ZrCore_Array_Free(g_wasm_state, &uris);
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to enumerate workspace diagnostics");
    }

    result = cJSON_CreateArray();
    if (result == ZR_NULL) {
        ZrCore_Array_Free(g_wasm_state, &uris);
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Out of memory");
    }

    for (TZrSize index = 0U; index < uris.length; index++) {
        SZrString *const *uri = (SZrString *const *)ZrCore_Array_Get(&uris, index);
        SZrArray diagnostics = {0};
        SZrFileVersion *fileVersion;
        char resultId[ZR_LSP_DIAGNOSTIC_RESULT_ID_MAX];
        const char *uriText;
        cJSON *report;
        cJSON *items;
        TZrBool serialized;

        if (uri == ZR_NULL || *uri == ZR_NULL) {
            ZrCore_Array_Free(g_wasm_state, &uris);
            cJSON_Delete(result);
            return ZrLanguageServer_Wasm_ErrorResponse(
                    ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE,
                    "Workspace diagnostic URI is unavailable");
        }
        ZrCore_Array_Init(g_wasm_state,
                          &diagnostics,
                          sizeof(SZrLspDiagnostic *),
                          ZR_LSP_ARRAY_INITIAL_CAPACITY);
        if (!ZrLanguageServer_Lsp_GetDiagnostics(g_wasm_state,
                                                  (SZrLspContext *)context,
                                                  *uri,
                                                  &diagnostics) ||
            !ZrLanguageServer_LspDiagnosticStore_BuildResultId(g_wasm_state,
                                                                (SZrLspContext *)context,
                                                                *uri,
                                                                &diagnostics,
                                                                resultId,
                                                                sizeof(resultId))) {
            free_lsp_diagnostic_array(g_wasm_state, &diagnostics);
            ZrCore_Array_Free(g_wasm_state, &uris);
            cJSON_Delete(result);
            return ZrLanguageServer_Wasm_ErrorResponse(
                    ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE,
                    "Failed to build workspace diagnostic report");
        }

        report = cJSON_CreateObject();
        uriText = string_to_cstr(g_wasm_state, *uri);
        fileVersion = ZrLanguageServer_Lsp_GetDocumentFileVersion((SZrLspContext *)context, *uri);
        items = ZrLanguageServer_Wasm_SerializeDiagnostics(g_wasm_state, &diagnostics, *uri);
        serialized = report != ZR_NULL && uriText != ZR_NULL && items != ZR_NULL &&
                     cJSON_AddStringToObject(report, "uri", uriText) != ZR_NULL &&
                     (fileVersion != ZR_NULL && fileVersion->isOpenDocument
                          ? cJSON_AddNumberToObject(report, "version", fileVersion->version)
                          : cJSON_AddNullToObject(report, "version")) != ZR_NULL &&
                     cJSON_AddStringToObject(report, "resultId", resultId) != ZR_NULL;
        if (serialized && cJSON_AddItemToObject(report, "items", items)) {
            items = ZR_NULL;
            serialized = cJSON_AddItemToArray(result, report);
        } else {
            serialized = ZR_FALSE;
        }
        if (!serialized) {
            cJSON_Delete(items);
            cJSON_Delete(report);
            free_cstr(g_wasm_state, uriText);
            free_lsp_diagnostic_array(g_wasm_state, &diagnostics);
            ZrCore_Array_Free(g_wasm_state, &uris);
            cJSON_Delete(result);
            return ZrLanguageServer_Wasm_ErrorResponse(
                    ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE,
                    "Failed to serialize workspace diagnostic report");
        }
        free_cstr(g_wasm_state, uriText);
        free_lsp_diagnostic_array(g_wasm_state, &diagnostics);
    }

    ZrCore_Array_Free(g_wasm_state, &uris);
    return ZrLanguageServer_Wasm_SuccessResponse(result);
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 查询可见范围内的提示后投影为 LSP 数组；空结果仍为成功。 */
const char* wasm_ZrLspGetInlayHints(void* context,
                                    const char* uri,
                                    int uriLen,
                                    int startLine,
                                    int startCharacter,
                                    int endLine,
                                    int endCharacter) {
    SZrString *uriStr;
    SZrLspRange range;
    SZrArray hints;

    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }

    uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }

    range.start.line = startLine;
    range.start.character = startCharacter;
    range.end.line = endLine;
    range.end.character = endCharacter;

    ZrCore_Array_Init(g_wasm_state, &hints, sizeof(SZrLspInlayHint*), ZR_LSP_ARRAY_INITIAL_CAPACITY);
    if (ZrLanguageServer_Lsp_GetInlayHints(g_wasm_state,
                                           (SZrLspContext*)context,
                                           uriStr,
                                           range,
                                           &hints)) {
        cJSON *data = serialize_inlay_hints(g_wasm_state, &hints);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);
        ZrLanguageServer_Lsp_FreeInlayHints(g_wasm_state, &hints);
        return jsonStr;
    }

    ZrLanguageServer_Lsp_FreeInlayHints(g_wasm_state, &hints);
    return ZrLanguageServer_Wasm_SuccessResponse(cJSON_CreateArray());
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 工作区搜索词由 bridge 编码为 UTF-8，结果借用 native 符号直到 JSON 完成。 */
const char* wasm_ZrLspGetWorkspaceSymbols(void* context, const char* query, int queryLen) {
    if (g_wasm_state == ZR_NULL || context == ZR_NULL || query == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }

    SZrString *queryStr = cstr_to_string(g_wasm_state, query, queryLen);
    if (queryStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create query string");
    }

    SZrArray symbols;
    ZrCore_Array_Init(g_wasm_state, &symbols, sizeof(SZrLspSymbolInformation*), ZR_LSP_ARRAY_INITIAL_CAPACITY);

    if (ZrLanguageServer_Lsp_GetWorkspaceSymbols(g_wasm_state, (SZrLspContext*)context, queryStr, &symbols)) {
        cJSON *data = serialize_symbol_array(g_wasm_state, &symbols);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);

        for (TZrSize i = 0; i < symbols.length; i++) {
            SZrLspSymbolInformation **symbolPtr =
                (SZrLspSymbolInformation **)ZrCore_Array_Get(&symbols, i);
            if (symbolPtr != ZR_NULL && *symbolPtr != ZR_NULL) {
                ZrCore_Memory_RawFree(g_wasm_state->global, *symbolPtr, sizeof(SZrLspSymbolInformation));
            }
        }
        ZrCore_Array_Free(g_wasm_state, &symbols);
        return jsonStr;
    }

    ZrCore_Array_Free(g_wasm_state, &symbols);
    return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to get workspace symbols");
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* native 虚拟声明由扩展文档提供器读取，序列化前先复制 GC 字符串。 */
const char* wasm_ZrLspGetNativeDeclarationDocument(void* context, const char* uri, int uriLen) {
    SZrString *uriStr;
    SZrString *documentText = ZR_NULL;
    const char *text = ZR_NULL;

    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }

    uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }

    if (!ZrLanguageServer_Lsp_GetNativeDeclarationDocument(g_wasm_state,
                                                           (SZrLspContext*)context,
                                                           uriStr,
                                                           &documentText) ||
        documentText == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to get native declaration document");
    }

    text = string_to_cstr(g_wasm_state, documentText);
    if (text == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to serialize native declaration document");
    }

    {
        cJSON *data = cJSON_CreateString(text);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);
        free_cstr(g_wasm_state, text);
        return jsonStr;
    }
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 扩展专用悬停保留 section 元数据，无内容时沿用成功 null。 */
const char* wasm_ZrLspGetRichHover(void* context, const char* uri, int uriLen,
                              int line, int character) {
    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }

    SZrString *uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }

    SZrLspPosition position;
    position.line = line;
    position.character = character;

    SZrLspRichHover *hover = ZR_NULL;
    if (ZrLanguageServer_Lsp_GetRichHover(g_wasm_state,
                                          (SZrLspContext*)context,
                                          uriStr,
                                          position,
                                          &hover) &&
        hover != ZR_NULL) {
        cJSON *data = serialize_rich_hover(g_wasm_state, hover);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);
        ZrLanguageServer_Lsp_FreeRichHover(g_wasm_state, hover);
        return jsonStr;
    }

    return ZrLanguageServer_Wasm_SuccessResponse(cJSON_CreateNull());
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 项目视图请求按选定项目 URI 获取摘要，JSON 返回后释放原生列表。 */
const char* wasm_ZrLspGetProjectModules(void* context, const char* projectUri, int projectUriLen) {
    SZrString *projectUriStr;
    SZrArray modules;

    if (g_wasm_state == ZR_NULL || context == ZR_NULL || projectUri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }

    projectUriStr = cstr_to_string(g_wasm_state, projectUri, projectUriLen);
    if (projectUriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create project URI string");
    }

    ZrCore_Array_Init(g_wasm_state, &modules, sizeof(SZrLspProjectModuleSummary*), ZR_LSP_ARRAY_INITIAL_CAPACITY);
    if (ZrLanguageServer_Lsp_GetProjectModules(g_wasm_state,
                                               (SZrLspContext*)context,
                                               projectUriStr,
                                               &modules)) {
        cJSON *data = serialize_project_modules(g_wasm_state, &modules);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);
        ZrLanguageServer_Lsp_FreeProjectModules(g_wasm_state, &modules);
        return jsonStr;
    }

    ZrLanguageServer_Lsp_FreeProjectModules(g_wasm_state, &modules);
    return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to get project modules");
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 文档高亮未命中时返回成功空数组，保持客户端查询可继续进行。 */
const char* wasm_ZrLspGetDocumentHighlights(void* context, const char* uri, int uriLen,
                                      int line, int character) {
    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }

    SZrString *uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }

    SZrLspPosition position;
    position.line = line;
    position.character = character;

    SZrArray highlights;
    ZrCore_Array_Init(g_wasm_state, &highlights, sizeof(SZrLspDocumentHighlight*), ZR_LSP_ARRAY_INITIAL_CAPACITY);

    if (ZrLanguageServer_Lsp_GetDocumentHighlights(
            g_wasm_state,
            (SZrLspContext*)context,
            uriStr,
            position,
            &highlights)) {
        cJSON *data = serialize_highlights(&highlights);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);

        for (TZrSize i = 0; i < highlights.length; i++) {
            SZrLspDocumentHighlight **highlightPtr =
                (SZrLspDocumentHighlight **)ZrCore_Array_Get(&highlights, i);
            if (highlightPtr != ZR_NULL && *highlightPtr != ZR_NULL) {
                ZrCore_Memory_RawFree(g_wasm_state->global, *highlightPtr, sizeof(SZrLspDocumentHighlight));
            }
        }
        ZrCore_Array_Free(g_wasm_state, &highlights);
        return jsonStr;
    }

    ZrCore_Array_Free(g_wasm_state, &highlights);
    return ZrLanguageServer_Wasm_SuccessResponse(cJSON_CreateArray());
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 输出 native 已编码的完整 token 流，浏览器侧不会重新编号 legend。 */
const char* wasm_ZrLspGetSemanticTokens(void* context, const char* uri, int uriLen) {
    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }

    SZrString *uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }

    SZrArray tokens;
    ZrCore_Array_Init(g_wasm_state, &tokens, sizeof(TZrUInt32), ZR_LSP_SEMANTIC_TOKEN_INITIAL_CAPACITY);

    if (ZrLanguageServer_Lsp_GetSemanticTokens(g_wasm_state, (SZrLspContext*)context, uriStr, &tokens)) {
        cJSON *data = serialize_semantic_tokens(&tokens);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);
        ZrCore_Array_Free(g_wasm_state, &tokens);
        return jsonStr;
    }

    ZrCore_Array_Free(g_wasm_state, &tokens);
    return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to get semantic tokens");
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 预检查只返回范围及占位符；实际重命名仍需单独调用 Rename。 */
const char* wasm_ZrLspPrepareRename(void* context, const char* uri, int uriLen,
                               int line, int character) {
    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }

    SZrString *uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }

    SZrLspPosition position;
    SZrLspRange range;
    SZrString *placeholder = ZR_NULL;
    position.line = line;
    position.character = character;

    if (ZrLanguageServer_Lsp_PrepareRename(
            g_wasm_state,
            (SZrLspContext*)context,
            uriStr,
            position,
            &range,
            &placeholder)) {
        cJSON *data = cJSON_CreateObject();
        const char *placeholderStr = string_to_cstr(g_wasm_state, placeholder);

        cJSON_AddItemToObject(data, ZR_LSP_FIELD_RANGE, serialize_lsp_range(range));
        cJSON_AddStringToObject(data, ZR_LSP_FIELD_PLACEHOLDER, placeholderStr != ZR_NULL ? placeholderStr : "");
        if (placeholderStr != ZR_NULL) {
            free_cstr(g_wasm_state, placeholderStr);
        }
        return ZrLanguageServer_Wasm_SuccessResponse(data);
    }

    return ZrLanguageServer_Wasm_SuccessResponse(cJSON_CreateNull());
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 全文格式化结果转成文本编辑数组，并在退出前调用专门的释放函数。 */
const char* wasm_ZrLspGetFormatting(void* context, const char* uri, int uriLen,
                               int tabSize, int insertSpaces) {
    SZrString *uriStr;
    SZrArray edits;
    SZrLspFormattingOptions options;

    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }

    uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }

    options.tabSize = tabSize;
    options.insertSpaces = insertSpaces != 0 ? ZR_TRUE : ZR_FALSE;
    ZrCore_Array_Init(g_wasm_state, &edits, sizeof(SZrLspTextEdit *), ZR_LSP_SMALL_ARRAY_INITIAL_CAPACITY);
    if (ZrLanguageServer_Lsp_GetFormatting(g_wasm_state, (SZrLspContext*)context, uriStr, &options, &edits)) {
        cJSON *data = serialize_text_edits(g_wasm_state, &edits);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);
        ZrLanguageServer_Lsp_FreeTextEdits(g_wasm_state, &edits);
        return jsonStr;
    }

    ZrLanguageServer_Lsp_FreeTextEdits(g_wasm_state, &edits);
    return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to get formatting edits");
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 范围格式化保留 worker 传入的 UTF-16 行列边界，编辑数组由 native 持有。 */
const char* wasm_ZrLspGetRangeFormatting(void* context,
                                    const char* uri,
                                    int uriLen,
                                    int startLine,
                                    int startCharacter,
                                    int endLine,
                                    int endCharacter,
                                    int tabSize,
                                    int insertSpaces) {
    SZrString *uriStr;
    SZrLspRange range;
    SZrArray edits;
    SZrLspFormattingOptions options;

    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }

    uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }

    range.start.line = startLine;
    range.start.character = startCharacter;
    range.end.line = endLine;
    range.end.character = endCharacter;
    options.tabSize = tabSize;
    options.insertSpaces = insertSpaces != 0 ? ZR_TRUE : ZR_FALSE;

    ZrCore_Array_Init(g_wasm_state, &edits, sizeof(SZrLspTextEdit *), ZR_LSP_SMALL_ARRAY_INITIAL_CAPACITY);
    if (ZrLanguageServer_Lsp_GetRangeFormatting(g_wasm_state,
                                                (SZrLspContext*)context,
                                                uriStr,
                                                range,
                                                &options,
                                                &edits)) {
        cJSON *data = serialize_text_edits(g_wasm_state, &edits);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);
        ZrLanguageServer_Lsp_FreeTextEdits(g_wasm_state, &edits);
        return jsonStr;
    }

    ZrLanguageServer_Lsp_FreeTextEdits(g_wasm_state, &edits);
    return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to get range formatting edits");
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* CodeAction 将修复编辑与 URI 绑定；无建议时返回成功空数组。 */
const char* wasm_ZrLspGetCodeActions(void* context,
                                const char* uri,
                                int uriLen,
                                int startLine,
                                int startCharacter,
                                int endLine,
                                int endCharacter) {
    SZrString *uriStr;
    SZrLspRange range;
    SZrArray actions;

    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }

    uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }

    range.start.line = startLine;
    range.start.character = startCharacter;
    range.end.line = endLine;
    range.end.character = endCharacter;

    ZrCore_Array_Init(g_wasm_state, &actions, sizeof(SZrLspCodeAction *), ZR_LSP_SMALL_ARRAY_INITIAL_CAPACITY);
    if (ZrLanguageServer_Lsp_GetCodeActions(g_wasm_state,
                                            (SZrLspContext*)context,
                                            uriStr,
                                            range,
                                            &actions)) {
        cJSON *data = serialize_code_actions(g_wasm_state, uri, &actions);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);
        ZrLanguageServer_Lsp_FreeCodeActions(g_wasm_state, &actions);
        return jsonStr;
    }

    ZrLanguageServer_Lsp_FreeCodeActions(g_wasm_state, &actions);
    return ZrLanguageServer_Wasm_SuccessResponse(cJSON_CreateArray());
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 折叠能力的结果在释放 native range 集合前序列化。 */
const char* wasm_ZrLspGetFoldingRanges(void* context, const char* uri, int uriLen) {
    SZrString *uriStr;
    SZrArray ranges;

    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }

    uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }

    ZrCore_Array_Init(g_wasm_state, &ranges, sizeof(SZrLspFoldingRange *), ZR_LSP_ARRAY_INITIAL_CAPACITY);
    if (ZrLanguageServer_Lsp_GetFoldingRanges(g_wasm_state, (SZrLspContext*)context, uriStr, &ranges)) {
        cJSON *data = serialize_folding_ranges(g_wasm_state, &ranges);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);
        ZrLanguageServer_Lsp_FreeFoldingRanges(g_wasm_state, &ranges);
        return jsonStr;
    }

    ZrLanguageServer_Lsp_FreeFoldingRanges(g_wasm_state, &ranges);
    return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to get folding ranges");
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 单位置选择也按数组返回，供 LSP 客户端按位置顺序配对。 */
const char* wasm_ZrLspGetSelectionRange(void* context,
                                   const char* uri,
                                   int uriLen,
                                   int line,
                                   int character) {
    SZrString *uriStr;
    SZrLspPosition position;
    SZrArray ranges;

    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }

    uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }

    position.line = line;
    position.character = character;

    ZrCore_Array_Init(g_wasm_state, &ranges, sizeof(SZrLspSelectionRange *), ZR_LSP_SMALL_ARRAY_INITIAL_CAPACITY);
    if (ZrLanguageServer_Lsp_GetSelectionRanges(g_wasm_state,
                                                (SZrLspContext*)context,
                                                uriStr,
                                                &position,
                                                1,
                                                &ranges)) {
        cJSON *data = serialize_selection_ranges(&ranges);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);
        ZrLanguageServer_Lsp_FreeSelectionRanges(g_wasm_state, &ranges);
        return jsonStr;
    }

    ZrLanguageServer_Lsp_FreeSelectionRanges(g_wasm_state, &ranges);
    return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to get selection ranges");
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 文档链接保留目标 URI 与提示，返回后释放 native 链接集合。 */
const char* wasm_ZrLspGetDocumentLinks(void* context, const char* uri, int uriLen) {
    SZrString *uriStr;
    SZrArray links;

    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }

    uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }

    ZrCore_Array_Init(g_wasm_state, &links, sizeof(SZrLspDocumentLink *), ZR_LSP_SMALL_ARRAY_INITIAL_CAPACITY);
    if (ZrLanguageServer_Lsp_GetDocumentLinks(g_wasm_state, (SZrLspContext*)context, uriStr, &links)) {
        cJSON *data = serialize_document_links(g_wasm_state, &links);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);
        ZrLanguageServer_Lsp_FreeDocumentLinks(g_wasm_state, &links);
        return jsonStr;
    }

    ZrLanguageServer_Lsp_FreeDocumentLinks(g_wasm_state, &links);
    return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to get document links");
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
#endif
/* 将镜头位置和扩展命令参数打包为 LSP CodeLens 数组。 */
const char* wasm_ZrLspGetCodeLens(void* context, const char* uri, int uriLen) {
    SZrString *uriStr;
    SZrArray lenses;

    if (g_wasm_state == ZR_NULL || context == ZR_NULL || uri == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INVALID_PARAMS_CODE, "Invalid parameters");
    }

    uriStr = cstr_to_string(g_wasm_state, uri, uriLen);
    if (uriStr == ZR_NULL) {
        return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to create URI string");
    }

    ZrCore_Array_Init(g_wasm_state, &lenses, sizeof(SZrLspCodeLens *), ZR_LSP_SMALL_ARRAY_INITIAL_CAPACITY);
    if (ZrLanguageServer_Lsp_GetCodeLens(g_wasm_state, (SZrLspContext*)context, uriStr, &lenses)) {
        cJSON *data = serialize_code_lenses(g_wasm_state, &lenses);
        const char *jsonStr = ZrLanguageServer_Wasm_SuccessResponse(data);
        ZrLanguageServer_Lsp_FreeCodeLens(g_wasm_state, &lenses);
        return jsonStr;
    }

    ZrLanguageServer_Lsp_FreeCodeLens(g_wasm_state, &lenses);
    return ZrLanguageServer_Wasm_ErrorResponse(ZR_LSP_JSON_RPC_INTERNAL_ERROR_CODE, "Failed to get code lens");
}

} // extern "C"

#endif // ZR_WASM_BUILD
