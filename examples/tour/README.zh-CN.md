# ZR 八站入门

先确认 `zr help run` 能显示帮助，再在仓库根目录依次尝试下表的命令。每一站都能单独运行。带 `return` 的脚本会显示返回值；第四站用 `println` 自己输出一行文字。

| 命令 | 动手试试 | 初始输出 |
| --- | --- | --- |
| `zr examples/tour/01-values.zr` | 将乘员数从 6 改为 7，观察剩余座位数。 | `2` |
| `zr examples/tour/02-functions.zr` | 找到 `distance` 的参数和返回类型，再改调用处的速度。 | `42` |
| `zr examples/tour/03-collections.zr` | 把第一个读数从 5 改为 6；下标从 0 开始。 | `18` |
| `zr examples/tour/04-strings.zr` | 改问候语，再观察 `println` 输出的换行。 | `Hello, traveler!` |
| `zr examples/tour/05-modules` | 打开 `05-modules/src/support/units.zr`，看看导入的函数怎样把小时换算成分钟。 | `120` |
| `zr examples/tour/06-errors.zr` | 将 `board(0)` 改成 `board(1)`，比较正常返回和异常处理的结果。 | `No seats left` |
| `zr examples/tour/07-tasks.zr` | 改任务里的算式，通过 `completion.result()` 读取结果。 | `42` |
| `zr examples/tour/package` | 沿 `tour.zrp` 的 `$tourmath` 路径打开 `math/math.zrp`；`import("&tourmath")` 加载这个依赖的入口。 | `42` |

准备写自己的程序时，运行 `zr new voyage`，打开 `voyage/src/main.zr`，再用 `zr run voyage` 运行。只检查代码可用 `zr check voyage`。

[English tour](README.md) · [中文语言指南](../../docs/wiki/language-guide.md)
