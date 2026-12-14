# ZR VM

ZR 是面向模块化应用、原生互操作与多后端执行的静态语言。此仓库包含 C11 运行时、解析器、标准库、CLI、语言服务器、VS Code 扩展和 Rust 绑定。

项目仍在开发中。语言表层、已实现行为与验证状态见 [语言指南](docs/wiki/language-guide.md)、[语言规范](docs/zr_language_specification.md)和 [Wiki](docs/wiki/README.md)。

## Learn

Run `zr hello.zr` to start a script or `zr new demo` to create a project. The [Tour of ZR](examples/tour/README.md) takes you from values and functions to tasks and a local package. 中文读者可从[八站入门](examples/tour/README.zh-CN.md)开始，或查阅[语言指南](docs/wiki/language-guide.md)。

Use `zr lint src` to check style and `zr lint --fix src` to format files. A JSON [`.zrlint` configuration](docs/cli-and-tooling/zr-lint.md) shares the same rules with VS Code.

## Reference and internals

See the [language specification](docs/zr_language_specification.md), [support matrix](docs/wiki/06-reference/status-matrix.md) and [contributor build instructions](docs/wiki/04-tools/build-validation.md).

For optional checks on handwritten and generated ZR, see [condition chains](CONTRIBUTING.md#checking-zr-condition-chains) and [statement granularity](CONTRIBUTING.md#reviewing-statement-granularity).

## 目录

| 路径 | 内容 |
| --- | --- |
| `zr_vm_common`, `zr_vm_core` | 公共 ABI、内存、对象和字节码运行时 |
| `zr_vm_parser` | 词法、语法、语义和编译后端 |
| `zr_vm_library`, `zr_vm_lib_*` | 项目系统、标准模块和原生能力 |
| `zr_vm_cli` | 项目运行、构建、REPL 和调试入口 |
| `zr_vm_language_server*` | 原生/WASM LSP 和 VS Code 扩展 |
| `zr_vm_rust_binding` | C ABI、Rust sys crate 和安全封装 |
| `zr_vm_aot` | 当前 AOT backend，以及被契约测试使用的历史参考文件，见 [目录状态](zr_vm_aot/README.md) |
| `tests` | 回归、集成、固定输入与验证 harness |
| `docs` | 语言指南、模块文档、设计与验收记录 |

更多操作见 [构建与第一个项目](docs/wiki/02-getting-started.md)、[CLI 文档](docs/cli-and-tooling/zr-vm-cli-command-system.md)、[StrictNoGC 项目](docs/cli-and-tooling/strict-no-gc.md)和 [测试验证](docs/wiki/04-tools/testing.md)。
