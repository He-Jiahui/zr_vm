---
related_code:
  - zr_vm_cli/src/zr_vm_cli/command/command.h
  - zr_vm_cli/src/zr_vm_cli/command/command.c
  - zr_vm_cli/src/zr_vm_cli/app/app.c
  - zr_vm_cli/src/zr_vm_cli/runtime/runtime.c
  - zr_vm_cli/src/zr_vm_cli/compiler/compiler.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl_session.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl_term.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl_line.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl_tui.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl_vim.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl_lsp.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl_workspace.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl_search.c
implementation_files:
  - zr_vm_cli/src/zr_vm_cli/command/command.c
  - zr_vm_cli/src/zr_vm_cli/app/app.c
  - zr_vm_cli/src/zr_vm_cli/runtime/runtime.c
  - zr_vm_cli/src/zr_vm_cli/compiler/compiler.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl_session.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl_term.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl_line.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl_tui.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl_vim.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl_lsp.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl_workspace.c
  - zr_vm_cli/src/zr_vm_cli/repl/repl_search.c
plan_sources:
  - user: 2026-09-09 在 docs/wiki 构建完整 ZrVm 说明书
  - docs/cli-and-tooling/zr-vm-cli-command-system.md
tests:
  - tests/cli/test_cli_args.c
  - tests/cli/test_cli_repl_e2e.c
  - tests/cli/test_cli_repl_frontend.py
  - tests/cli/test_cli_project_incremental.c
  - tests/cli/test_cli_zrm_fixture.c
  - tests/cmake/run_cli_suite.cmake
doc_type: module-detail
---

# `zr_vm_cli`

## 模式

`SZrCliCommand.mode` 是唯一分发依据，当前枚举为 `HELP`、`VERSION`、`REPL`、
`RUN_PROJECT`、`COMPILE_PROJECT`、`RUN_INLINE`、`RUN_PROJECT_MODULE`、
`DUMP_ZRP_METADATA`、`DIFF_ZRP_METADATA`、`CHECK_ZRP_METADATA_VERSION`、
`MIGRATE_SYNTAX` 和 `TEST`。

| 命令 | 作用 |
| --- | --- |
| `zr_vm_cli` | 进入 REPL |
| `zr_vm_cli app.zrp` | 按 `.zrp.entry` 运行项目 |
| `zr_vm_cli --compile app.zrp` | 只编译，输出 `.zro`/metadata |
| `zr_vm_cli --compile app.zrp --run` | 编译后按 binary 路径运行 |
| `zr_vm_cli -e 'return 1 + 2;'` / `-c` | bare global inline 运行 |
| `zr_vm_cli --project app.zrp -m tools.seed` | 指定模块运行 |
| `zr_vm_cli test app.zrp` | 编译 Test phase 并运行 TestManifest |
| `--help` / `--version` | 独占帮助/版本输出 |

In binary mode, an unreadable, obsolete or stale `.zro` falls back to the matching source. This applies to both the entry and imports. A binary-only deployment still needs valid bytecode. Generate project artifacts with `--compile`; do not commit generated `.zro` or `.zri` files.

运行修饰符包括 `--execution-mode interp|binary`、`--emit-executed-via`、
`--intermediate`、`--incremental`、`--debug`、`--debug-address <host:port>`、`--debug-wait`、
`--profile <file>`、`--coverage <file>`、`--dump-bytecode <file>` 和
`--heap-summary <file>`。`--` 是唯一透传分隔符，之后的参数写入
`zr.system.process.arguments`；第 0 项是入口标识，第 1 项开始是用户参数。

`--help`/`--version` 不能和其它 flag 混用；`-m` 必须与 `--project` 同时出现且不与
`--compile` 组合；inline 模式不接受 compile/debug 修饰符；execution mode 只在有 active
run path 时有效。解析错误在 dispatch 前返回，不会创建 VM state。

## REPL

REPL 支持 `:help`、`:quit`、`:reset`、`:type <expression>`、`:bindings`、`:history`、
`:load <file>`、`:clear`、`:tui`、`:workspace`、`:project`、`:files`、`:open`、`:symbols`
和 `:search`。管道或重定向 stdin 仍用空行提交多行缓冲，以保持脚本和现有测试协议。
交互终端启用行编辑、历史、Tab 补全。`--tui` 或 `:tui` 进入全屏界面：网格渲染、语法高亮、
实时终端尺寸、工作区文件栏、LSP 补全/悬停/诊断，以及 Vim 编辑（Insert/Normal/Visual/Command）。
Ctrl-S 或 Normal 下的 Enter 提交当前 cell；`Z` 回到行模式。`:open` 把文件读进编辑缓冲，
`:load` 则直接编译运行。`:search` 通过 HTTPS 查询公开 Instant Answer 接口，并只抽出标题、摘要和链接。

成功提交会发布 successor closure，绑定可跨 cell 观察；这不等于每次提交共享同一个
runtime object。裸表达式包装成 `return <expr>;`，声明、控制流和显式 return 不包装。
`:type` 只执行 parser/type inference，输出 Type、constant、numeric range、logical flow、
ownership/reference 和 call facts，绝不执行目标表达式。

## 项目编译和缓存

compile handler 从 `.zrp.entry` 建 module graph，`--incremental` 使用
`binary/.zr_cli_manifest` 记录源码 hash/imports/可达模块；依赖变化传播重编译，失去可达性的
旧 `.zro/.zri` 被标记 stale。`--intermediate` 额外写 `.zri`，`--emit-zrm` 写 package
容器。source-first、binary-first 和 AOT 运行最终都通过 library/core loader，CLI 不复制
binary decoder。

## 元数据和诊断

`--dump-zrp-metadata`、`--diff-zrp-metadata`、`--check-zrp-metadata-version` 用结构化 JSON
读取 project manifest；`migrate syntax <path> --check|--write` 只对明确的 legacy token 生成
edit，`--check` 不改文件，`--write` 通过当前 parser 重验证后才原子覆盖。退出码约定：0
成功，1 用户程序/测试失败，2 命令误用，3 runner/VM
基础设施失败。宿主可用 `ZrCli_Command_Parse` 直接获得结构化 command 对象。

### Source files and project directories

`zr_vm_cli hello.zr` runs top-level code using the file’s directory as its source root. Sibling modules resolve there even when the shell is in another directory. This implicit project needs no `.zrp` and creates no temporary manifest. `zr_vm_cli .` selects the directory’s single `.zrp`; if several exist, specify one of the reported paths. Explicit manifest paths and module overrides still use the declared project roots.

### The `zr` command

Install the CLI with CMake’s install step and put its `bin` directory on `PATH`. Both `zr` and `zr_vm_cli` accept the same commands. `zr help` lists the verbs; `zr help build` shows the build form. Existing flag-based invocations remain available.

| Command | Effect |
| --- | --- |
| `zr new demo` | Create `demo/demo.zrp`, `src/main.zr`, and ignores for generated files in a new directory. |
| `zr demo` or `zr run demo` | Run the project. A `.zr` file runs directly. |
| `zr build [project]` | Incrementally compile reachable modules. The default project is the current directory. |
| `zr check [project]` | Compile reachable source for diagnostics without running the program or publishing artifacts. |
| `zr fmt file.zr` | Format a source file in place with the editor indentation rules. |
| `zr test [project]` | Discover and run the project tests. |
| `zr repl` | Start an interactive session. |
| `zr repl --tui` | Start the REPL in the full-screen terminal UI. |
