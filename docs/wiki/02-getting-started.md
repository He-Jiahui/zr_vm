---
related_code:
  - CMakeLists.txt
  - zr_vm_cli/src/zr_vm_cli
  - zr_vm_library/include/zr_vm_library/project.h
  - zr_vm_library/include/zr_vm_library/common_state.h
  - tests/fixtures/projects/hello_world
  - tests/fixtures/projects/syntax_reference_v1
implementation_files:
  - CMakeLists.txt
  - zr_vm_cli/src/zr_vm_cli
  - zr_vm_library/src/zr_vm_library/project/project.c
plan_sources:
  - user: 2026-09-09 在 docs/wiki 构建完整 ZrVm 说明书
  - docs/cli-and-tooling/zr-vm-cli-command-system.md
tests:
  - tests/fixtures/projects/hello_world/hello_world.zrp
  - tests/cmake/run_cli_suite.cmake
  - tests/fixtures/projects/syntax_reference_v1/syntax_reference_v1.zrp
doc_type: workflow-detail
---

# 构建与第一个项目

**状态：`current`**

本页给出从源码 checkout 到运行 ZR 项目的最短路径。命令按仓库现有 CMake target 编写；完整选项见 [CLI](04-tools/cli.md)。

## Learn

With `zr` on your path, save `println("Hello, ZR!");` in `hello.zr` and run `zr hello.zr`. No project manifest is required for a script. Continue with the eight runnable stops in `examples/tour`, then try `zr new demo` and `zr run demo`. For building the compiler itself, see the [contributor build notes](04-tools/build-validation.md).

## 项目最小结构

`SZrLibrary_Project` 从 `.zrp` JSON manifest 读取以下逻辑字段：

```text
hello_world/
├─ hello_world.zrp       # project manifest
├─ src/
│  └─ main.zr            # module source
├─ bin/                  # .zro/.zri generated artifacts
└─ lib/                  # optional .zrm/package/native outputs
```

一个当前语法的入口源文件可以是：

<!-- first-program -->
```zr
println("Hello, ZR!");
```

Save this as `hello.zr` and run `zr hello.zr`. The console prelude provides `print(value)` without a newline and `println(value)` with one. Top-level statements run in order. If the entry module declares `main` and contains no return at module scope, ZR calls `main()` after those statements; its integer result becomes the CLI exit code. Imported modules do not automatically call their own `main`. An explicit top-level `return` retains the script-result convention.

## 执行模式

CLI 和 library runtime 都区分：

| 模式 | loader 行为 | 用途 |
|---|---|---|
| interpreter/source-first | 从 source 编译并执行，必要时产生 artifact | 开发、诊断、源码路径验证 |
| binary-first | 优先加载 `.zro`，必要时读取 `.zri`/metadata | 发布和快速启动 |
| AOT C/LLVM | 读取 canonical artifact，生成/加载 native entry | 生产性能和静态部署 |
| test | 建立测试 roots/manifest，执行测试隔离和报告 | 回归验证 |

模式不是语义开关：相同输入应保持返回值、异常分类、资源清理和模块 identity 一致；不一致应视为 backend/contract 缺陷。

## 常见故障定位

| 症状 | 优先检查 |
|---|---|
| 找不到项目 | `projectPath` 是否指向 `.zrp` 或项目目录，manifest `entry`/`source` 是否存在。 |
| 找不到导入 | module specifier 是否规范化，alias/package export 是否在 manifest，provider 是否已注册。 |
| stale/ABI mismatch | `.zro/.zri/.zrm` 与当前 runtime 的 schema/layout/signature hash 是否匹配，删除并重新生成产物。 |
| native symbol 错误 | descriptor module name、版本、能力位、provider phase 和 FFI signature。 |
| Windows 运行时 DLL 错误 | `ZR_VM_HOST_LIB_DIR`、PATH 以及 shared library 输出目录。 |
| CTest 大量失败 | 先区分 baseline 与本次变更；用单个 test executable 和 sanitizer 复现。 |

## 下一步

- 学习语法：[语言语法参考](03-language-syntax.md)。
- 嵌入宿主：[C API 总览](05-interop/c-api.md)。
- 需要 IDE：[语言服务器](04-tools/language-server.md)。
