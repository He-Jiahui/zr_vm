---
related_code:
  - zr_vm_core/include/zr_vm_core/exception.h
  - zr_vm_core/include/zr_vm_core/execution_control.h
  - zr_vm_core/include/zr_vm_core/debug.h
  - zr_vm_parser/src/zr_vm_parser/parser/parser_statements.c
  - zr_vm_lib_system/include/zr_vm_lib_system/exception_registry.h
  - zr_vm_lib_testing/include/zr_vm_lib_testing/module.h
  - zr_vm_lib_system/include/zr_vm_lib_system/exception.h
  - zr_vm_lib_system/src/zr_vm_lib_system/exception/exception.c
  - zr_vm_lib_system/src/zr_vm_lib_system/exception/exception_registry.c
  - zr_vm_cli/src/zr_vm_cli/runtime/runtime.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl_session.c
  - tests/harness/runtime_support.c
  - zr_vm_library/src/zr_vm_library/native_binding/native_binding_dispatch.c
  - zr_vm_core/include/zr_vm_core/value.h
  - zr_vm_core/src/zr_vm_core/function/function.c
implementation_files:
  - zr_vm_core/src/zr_vm_core/exception.c
  - zr_vm_core/src/zr_vm_core/execution_control.c
  - zr_vm_core/src/zr_vm_core/debug.c
  - zr_vm_lib_system/src/zr_vm_lib_system/exception/exception_registry.c
  - zr_vm_lib_testing/src/zr_vm_lib_testing/runtime/assertions.c
  - zr_vm_lib_system/src/zr_vm_lib_system/exception/exception.c
  - zr_vm_cli/src/zr_vm_cli/runtime/runtime.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl_session.c
  - tests/harness/runtime_support.c
  - zr_vm_library/src/zr_vm_library/native_binding/native_binding_dispatch.c
  - zr_vm_core/src/zr_vm_core/function/function.c
plan_sources:
  - user: 2026-09-09 在 docs/wiki 构建完整 ZrVm 说明书
  - docs/core-runtime/index.md
tests:
  - tests/core/test_exception.c
  - tests/exceptions/test_exceptions.c
  - tests/ffi/test_native_extern_contract.c
  - tests/fixtures/projects/syntax_reference_v1/negative
doc_type: language-reference
---

# 异常、诊断与失败传播

ZR 把 parser diagnostic、compile diagnostic 和 runtime exception 分成三条通道。它们都带
结构化状态，但生命周期不同：parser message 只在 parser state/revision 有效，runtime
exception 属于当前 state，provider/registry error 由对应 global 保存。宿主不能把某一路径的
`NULL`、负数或空字符串当成另一条路径的错误码。

## 源码语法

```ebnf
try-statement   = "try", block,
                  {"catch", "(", catch-parameters, ")", block},
                  ["finally", block] ;
catch-parameters = [parameter, {",", parameter}] ;
throw-statement = "throw", expr, ";" ;
```

`catch` 可以捕获一个带类型约束的错误参数；空参数 catch 只在 parser 接受且 semantic phase
允许的场景用于兜底。多个 catch 按声明顺序建立候选，具体匹配依据 canonical Error 类型。
`finally` 总会运行，包括 `return`、`throw`、`break`、`continue`、`yield` 和异常传播。

```zr
let fs = import("zr.system.fs");
let exception = import("zr.system.exception");
fn readConfig(path: string): string {
    try {
        return fs.readText(path);
    } catch (error: exception.IOException) {
        throw error;
    } finally {
        // 临时 guard 在这里释放
    }
}
```

`throw` 的表达式必须可归一化为 Error 或 provider 声明的异常类型。普通 `string` 会在
core exception normalizer 中包装成 runtime error（若调用上下文允许），但公共库应直接创建
具体 Error，以便调用方按类型捕获。

## 标准异常层级

`zr.system.exception` 提供 `Error`、`StackFrame`、`RuntimeError`、`NullReferenceError`、
`IOException`、`TypeError`、`MemoryError` 和 `ExceptionError`。Error 至少包含 `message`、
`stacks` 和原始 `exception` 关联；stack frame 在抛出点捕获，不保证跨 module reload 后仍
能解析到同一 function pointer。

| 异常 | 常见来源 | 调用者动作 |
| --- | --- | --- |
| `TypeError` | native 参数类型、property/index 类型不符 | 修正类型/检查 descriptor |
| `IOException` | 文件、socket、资源读写失败 | 捕获后关闭相关 handle |
| `NullReferenceError` | 对 null 解引用 | 增加 guard 或 optional access |
| `MemoryError` | GC/分配/预算失败 | 释放临时 root，降低批量或终止 state |
| `RuntimeError` | 任务、VM、未分类 runtime 错误 | 记录 stack 并按边界恢复 |
| `ExceptionError` | 已包装的宿主/用户异常 | 读取 `exception` 原值 |

## cleanup 与 pending control

编译器把控制转移编码为 pending-control 状态，再沿 cleanup edge 展开：

```text
body -> set pending control -> close innermost using/loan
     -> run finally -> close outer resources
     -> dispatch return/throw/break/continue/yield
```

如果 cleanup 自身抛异常，原始 pending control 会被保存在 exception cause/context 中；
实现不得静默覆盖最初错误。资源 close 设计为幂等，允许 finalizer 在显式 close 后再次检查。

## native callback 错误

`ZrLib_CallContext_CheckArity` is a non-raising predicate. In C, C++, or Rust, report a callback failure with `ZrLib_CallContext_SetErrorMessage` and return false. The bridge copies the message and creates the script error after the callback returns and leaves its native GC region. A Rust callback can return `Err`; Rust destructors run normally. Never retain the call context.

`RaiseTypeError`, `RaiseArityError`, and argument readers that invoke them can longjmp. They are C-only raising APIs; do not call them across Rust frames or C++ frames with destructors.

```c
TZrBool answer(ZrLibCallContext *ctx, SZrTypeValue *result) {
    if (!ZrLib_CallContext_CheckArity(ctx, 0, 0))
        return ZrLib_CallContext_SetErrorMessage(ctx, "answer takes no arguments");
    ZrLib_Value_SetInt(ctx->state, result, 42);
    return ZR_TRUE;
}
```

## parser 和 compiler diagnostic

parser diagnostic 通常包含：

| 字段 | 说明 |
| --- | --- |
| `code` | 稳定机器可读错误码 |
| `severity` | note、warning、error、fatal |
| `location` | source id、byte/line/column range |
| `message` | 当前语言环境下的文本 |
| `fixes` | 可选替换/插入建议 |

恢复后的 AST 节点可能带 invalid/recovered 标志。宿主应在 `hasError` 或
`hasFatalError` 为真时停止 compiler；不能因为 AST 非空就继续生成 artifact。跨线程/跨
generation 保存诊断时调用复制 API，把 range 和 message 复制到宿主-owned storage。

## unhandled handler

当前 provider 的动态调用可注册具名类型的回调；静态调用仍需统一 `function` 与类型化 callable 的描述。

```zr
let console = import("zr.system.console");
let exception = import("zr.system.exception");
let hooks: object = exception;
hooks.registerUnhandledException(fn(error: exception.Error) => {
    console.printErrorLine(error.message);
    return false; // 返回值的解释由实际调用 handler 的宿主决定
});
```

此接口只把一个函数值保存在当前 VM global 的单一槽中；后续注册会覆盖旧值。hint 中的
`(Error) -> bool` 描述函数形状，不规定宿主何时调用 handler、是否允许重入或如何处理 handler 自身抛错。

当前 CLI project runtime 与 REPL 的失败出口会记录异常并重置线程，没有调用此槽。测试宿主
`tests/harness/runtime_support.c` 则会同步调用 handler，并把 bool true 视为已消费异常；这是该宿主的策略，
不能推及其他执行入口。嵌入宿主需要自行定义分发边界、异常值的有效期与失败策略；注册成功不等于 handler 会运行。
已核查调用链及待确认的生产接入意图见 [Exception 台账](https://github.com/He-Jiahui/zr_vm/blob/main/docs/code-review/coverage/zr_vm_lib_system_exception.tsv)。


注册读取器还接受 VM closure 和原生函数指针，不校验 hint 的 `(Error) -> bool` 签名或原生地址。
宿主调用原生指针前必须保证非空入口满足 `FZrNativeFunction` ABI；原生指针和 native closure 所指向的代码及关联资源均须在 global 槽
仍可能引用它时保持有效；GC 不会延长原生代码映像的寿命。checkpoint 只接收满足可恢复条件的 VM 函数/闭包及对象图；NATIVE_POINTER 或 native closure 会使 capture 失败。

## 测试中的异常

`zr.testing.throws<E>(action: fn() -> void): E` 只接受同步 action，不隐式 await Task。成功
返回捕获的 E；未抛出、抛出错误类型或 action 自身执行失败都会生成结构化
`AssertionFailure`。failure 保存 assertion kind、source span、bounded expected/actual/
exception snapshot 和 truncation 标志。

## C 侧检查顺序

嵌入宿主建议遵循：

1. 检查每个 API 的 bool/status 返回值；
2. 失败时读取当前 state/global 的 exception 或 last-error message；
3. 先释放临时 root、call frame 和 native handle，再决定重试/终止；
4. 关闭 state 前清空未处理异常和 debugger/test callbacks。

不要把 `ZrLib_CallContext_Raise*` 之后的代码当作可达路径；这些声明为 `ZR_NO_RETURN`。
registry 的 ABI/version/phase 错误详见 [Native Registry](../03-modules/native-api.md)，
parser 错误恢复详见[诊断与错误恢复](diagnostics.md)。
