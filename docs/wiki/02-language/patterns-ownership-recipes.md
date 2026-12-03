---
related_code:
  - zr_vm_parser/include/zr_vm_parser/ast.h
  - zr_vm_parser/include/zr_vm_parser/compiler.h
  - zr_vm_parser/src/zr_vm_parser/parser/parser_switch_patterns.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_ownership_intrinsic.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_declarations.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_loops.c
  - zr_vm_parser/src/zr_vm_parser/compiler.c
  - docs/zr_language_specification.md
implementation_files:
  - zr_vm_parser/src/zr_vm_parser/parser/parser_switch_patterns.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_ownership_intrinsic.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_declarations.c
  - zr_vm_parser/src/zr_vm_parser/parser/parser_loops.c
  - zr_vm_parser/src/zr_vm_parser/compiler.c
  - zr_vm_core/src/zr_vm_core/ownership.c
plan_sources:
  - user: 2026-09-10 继续细化 Wiki，要求详细介绍语法规则和用例
  - docs/plans/syntax/README.md
  - docs/plans/syntax/2026-07-18-01-canonical-type-place-cfg-artifact-design.md
tests:
  - tests/parser/test_parser_recovery_ownership.c
  - tests/parser/test_type_inference.c
  - tests/parser/test_ownership_intrinsic_member_separation.c
  - tests/parser/test_syntax_reference_v1.c
  - tests/parser/test_numeric_foreach_cardinality_dataflow.c
doc_type: language-recipes
---

# 模式、所有权与资源清理配方

本页把容易在真实项目中混淆的三件事拆开：模式声明“绑定哪些名字”，ownership qualifier
决定“谁负责值”，`using`/`await` 决定“何时可以离开当前作用域”。parser 先建立 pattern
和 type AST；compiler 再做 shape、definite assignment、loan、drop 和 frame-safety 检查。
因此“能解析”不等于“可以移动或跨 await”。

## 1. 模式的语法形状

```ebnf
pattern          ::= identifier
                   | "{" pattern-entry {("," | ";") pattern-entry} "}"
                   | "[" [identifier {"," identifier}] "]"
pattern-entry    ::= identifier [":" identifier]
variable         ::= [access] ("var" | "let" | "const") pattern
                     [":" TypeRef] ["=" expression] ";"
foreach          ::= "for" "(" ("var" | "let") pattern [":" TypeRef]
                     "in" expression ")" block
```

下面使用 union 的默认变体演示两种解构：`localHost: host` 把字段 `host` 绑定到局部名 `localHost`；元组变体按位置绑定。

```zr
union Endpoint { @Address { host: string; port: int; } }
var endpoint = Endpoint.Address { host: "localhost", port: 8080 };
using {localHost: host, port} = endpoint;
union Pair { @Both(first: int, second: int); }
using [first, second] = Pair.Both(1, 2);
return port + first + second;
```

pattern 节点记录 source range、entry 顺序和 optional type/value；它不是运行时 object literal。
右侧值必须在绑定前可读取，重复局部名、未知 key、数组 arity 和不可解构类型由 compiler
报告，而不是把缺失字段默认为 null。

## 2. `var`、`let`、`const` 和初始化

当前 AST 用 `isConst` 表示不可重新赋值；`let` 是推荐的不可变局部写法，`const` 保留为
兼容输入。下面三种初始化路径的后续规则不同：

```zr
fn makeValue(): int { return 4; }
var inferred = makeValue();
let count: int = 0;
var handle: int;
handle = inferred + count;
return handle;
```

此处 `handle` 是整数示例，不持有文件资源。`var handle` 只有在 flow 能证明每个读取路径已写入时才可用。`let`/`const` 不能在声明后
再次赋值；构造函数中的 `const` 字段可由 compiler 追踪一次性初始化。`var const x` 不
是合法的“var + 后缀 const”语法。赋值右侧若包含 `await`、throw 或移交 ownership，flow
会把初始化拆成不同 basic block，确保失败路径不释放未初始化 slot。

## 3. ownership qualifier 和 intrinsic

资源类型可由 `Unique<T>`、`Shared<T>`、`Weak<T>` 等包装（具体组合受
canonical type 约束）。ownership intrinsic 用函数形状表达，不是普通成员调用：

```zr
resource class Handle {
    pub const fn read(): int { return 7; }
}
fn useHandle(): void {
    var owner: Unique<Handle> = own Handle();
    var sharedHandle = share(owner);
    var weakHandle = degrade(sharedHandle);
    var live = wake(weakHandle);
    drop(sharedHandle);
}
fn readBoxed(): int {
    var owner: Unique<Handle> = own Handle();
    var boxed: GcBox<Handle> = intoGc(owner);
    return boxed.read();
}
```

其意图是：

| 形式 | 语义 | 失败条件 |
| --- | --- | --- |
| `own T(args)` | 建立唯一 owner | expr 不是可拥有 resource/value |
| `share(owner)` | 增加共享控制块引用 | owner 已移动或不支持 shared |
| `degrade(shared)` | 产生 weak handle，不延长寿命 | 非 shared owner |
| `wake(weak)` | 尝试升级为可用借用/共享视图 | 对象已回收，结果可能是 null |
| `intoGc(owner)` | 将可管理对象交给 GC 生命周期 | native-only/raw pointer |
| `drop(owner)` | 显式结束当前 ownership | 仍有活动 borrow/loan |

这些 intrinsic 会生成 ownership SemIR fact 和 drop edge；不要把它们改写成任意函数名，
否则 backend 无法保留 move/borrow 语义。`drop` 后继续读取原名字是编译错误，弱引用升级
失败必须显式检查 null。

## 4. `using` 的三种形式

### 4.1 显式变体与成功分支

```zr
union Packet { Empty; Data(size: int); }
var packet = Packet.Data(4);
using (var [size]: Packet.Data = packet) {
    return size;
} else { return 0; }
```

`Packet.Data` 匹配时，第一个块能读取 `size`；其它变体进入 `else`。这段代码没有打开或关闭资源。

### 4.2 无块形式与默认变体

```zr
union Packet { Empty; @Data(size: int); }
var packet = Packet.Data(4);
using [size] = packet;
return size;
```

`@Data` 指定了默认变体，因此后面的语句可用 `using [size]` 取得其载荷。需要处理不同变体时，使用显式类型和 `else`。

### 4.3 嵌套匹配和失败路径

```zr
union Packet { Empty; Data(size: int); }
var input = Packet.Data(4);
var output = Packet.Empty;
using (var [n]: Packet.Data = input) {
    using (var [m]: Packet.Data = output) { return n + m; }
    else { return n; }
} else { return 0; }
```

这里 `output` 是 `Empty`，所以第二次匹配失败，内层 `else` 仍能读取外层绑定的 `n`。

## 5. 函数参数 passing mode

```zr
fn inspect(value: in int): int { return value; }
fn replace(value: out int): void { value = 7; }
fn mutate(value: ref int): void { value += 1; }
var value: int = 0;
replace(out value);
mutate(ref value);
return inspect(value);
```

| mode | 调用者要求 | callee 能做什么 | 是否可跨 await |
| --- | --- | --- | --- |
| 默认 value | 提供可复制/移动值 | 读取或取得自己的 ownership | 取决于结果类型 |
| `in` | 提供可读 place | 只读借用 | 不能保留活动 borrow |
| `out` | 提供可写 place | 初始化并写回 | 不能带未完成 loan |
| `ref` | 提供兼容可写 place | 读写原 place | 活动 ref 禁止跨 await |
| `scoped` | 提供作用域内 resource/view | 只在当前 scope 使用 | 必须在 scope 前结束 |

passing mode 同时写入 AST `SZrParameter`、canonical signature、native descriptor 和
call-binding hash。默认值可用于 value 参数；`out`/`ref` 与默认值组合会在 parameter
validation 阶段失败。调用端不能用临时 literal 充当 `ref`/`out` place。

## 6. 类型推断和模式 shape

推断按“initializer -> pattern shape -> declared TypeRef -> generic constraint”顺序进行：

```zr
union Shape { @Point { x: int; y: int; } }
var point = Shape.Point { x: 2, y: 3 };
using {x, y} = point;
union Pair { @Both(first: int, second: int); }
using [head, tail] = Pair.Both(x, y);
return head + tail;
```

若显式类型与 shape 冲突，报告 pattern mismatch；若类型是 open generic 或 unknown，
compiler 不能用字段名猜测其 shape。上述 `using` 中的 `local: field` 只改变局部绑定名，
不改变 source key；数组 pattern 不会自动收集剩余元素，超出声明的元素需由容器 API 另行
访问。

## 7. union 和 switch pattern

union 变体在 `switch` 中通过 pattern 选择：

```zr
union Result { Ok(value: int); Err(code: int); }
fn unwrap(result: Result): int {
    switch (result) {
        (Ok(value)) { return value; }
        (Err(code)) { return -code; }
    }
    return 0;
}
return unwrap(Result.Ok(7));
```

parser 为每个 case 保存 pattern AST；semantic phase 检查 variant 名称、payload shape 和
穷尽性。空 pattern `()` 可作为 fallback；它不能访问不存在的 payload。不同 variant 的
局部绑定只在各自 case block 生效，离开 case 后不应读取。缺失 case、重复 variant 或
payload 类型不匹配属于 semantic error，不是 parser error。

## 8. async、frame safety 和所有权

```zr
let task = import("zr.task");
async fn nextValue(value: int): task.Task<int> {
    await task.yieldNow();
    return value + 1;
}
```

`async fn` 显式声明任务返回类型。上例是源码 `await` 的正向编译用例；解析器能表示挂起点，并不表示当前字节码后端已经能编译它。只有生成字节码后才能验证此路径。挂起和恢复必须满足以下条件：

- 活动 `ref`、`in` borrow、`scoped` guard 已结束或可安全 frame 化；
- resource owner 被放入挂起 frame，恢复时仍属于同一 state/domain；
- native pointer、open socket、thread-affine lock 未被隐式复制；
- finally/using cleanup 在正常返回、fault 和 cancellation 上都有路径。

如果值不能 frame 化，应在 await 前复制成独立 owned value，或把异步操作移到不持有该 loan
的 helper。不要用“把指针存进全局”逃过检查；runtime 的 generation/GC 校验仍会拒绝 stale
访问。

## 9. closure、move 和捕获

```zr
fn makeCounter(): fn() -> int {
    var total = 0;
    return fn(): int {
        total += 1;
        return total;
    };
}
var next = makeCounter();
return next();
```

lambda parser 产生 child function 和 capture reference；compiler 的
`ExternalVariables_Analyze` 决定 capture 是 value、borrow 还是 ownership move。返回闭包
时，借用局部不能逃逸；可变 capture 需要唯一/受控共享语义。闭包中的 resource capture
会延长 owner 到闭包释放，但不能跨 isolated thread transfer，除非类型满足 Send/Sync。

## 10. 综合配方：安全文件处理

```zr
let system = import("zr.system");
fn copyText(sourcePath: string, targetPath: string): void {
    var text = system.fs.readText(sourcePath);
    system.fs.writeText(targetPath, text);
}
```

`readText` 和 `writeText` 处理整个文件，调用者持有文本而不是流句柄。调用 `copyText` 时须传入可读取的源路径和可写的目标路径。

## 11. C/AST 验证对应关系

模式和 ownership 的 C 查询不应从 token 文本重建：

| 需求 | 应读取 |
| --- | --- |
| 绑定名字和范围 | `SZrAstNode` pattern/declaration 节点（当前 parse snapshot 内） |
| 最终类型和 ownership | canonical `TypeId`、`SZrInferredType`、semantic ownership fact |
| cleanup 数量和顺序 | compiler scope/CFG cleanup registrations |
| 参数 mode | `SZrParameter.passingMode`、native `ZrLibParameterDescriptor` |
| 可跨 await 结论 | SemIR region/loan 和 task effect validation |

AST 释放使用 `ZrParser_Ast_Free`；semantic query 的字符串、fact pointer 和 declaration node
只在当前 generation 借用。C native callback 不能把 pattern 的 AST 地址或 ownership control
写进 module descriptor。宿主接口的 root/pin 规则见 [Native Callback 实战配方](../05-interop/native-callback-recipes.md)。

## 12. 错误到修复的对照表

| 诊断类别 | 典型代码 | 修复 |
| --- | --- | --- |
| pattern shape | unknown field、arity mismatch、variant mismatch | 修正 key/variant 或显式转换 |
| definite assignment | read before initialized | 在所有 flow 分支初始化，或改为 nullable |
| ownership move | use after move、double drop | 复制、share 或调整 owner 作用域 |
| borrow escape | return/field/closure 保存 borrowed view | 缩短 scope 或复制 owned value |
| cleanup | guard 未关闭、非 resource using | 实现/声明 cleanup contract，使用 using |
| async safety | loan/lock/resource 跨 await | await 前释放或 frame-safe 迁移 |
| thread safety | T 不满足 Send/Sync | 使用 transfer/clone 或 attached protocol |

这些诊断可能在不同阶段出现；先修复最早的 parser/shape 错误，再重新运行 semantic/flow，
不要用强制 cast、裸 native pointer 或关闭检查来掩盖 ownership 问题。
