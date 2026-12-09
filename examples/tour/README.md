# A Tour of ZR

[简体中文](README.zh-CN.md)

Start with `zr examples/tour/01-values.zr`. The CLI displays the value returned by the script. Each stop is independent, so edit one line and rerun it to see what changes. Run these paths from the repository root.

| Stop | What to try | Expected result |
| --- | --- | --- |
| `zr examples/tour/01-values.zr` | Change the number of passengers. | `2` spare seats |
| `zr examples/tour/02-functions.zr` | Read the argument and result types, then change the speed. | `42` |
| `zr examples/tour/03-collections.zr` | Change the first reading; array indices start at zero. | `18` |
| `zr examples/tour/04-strings.zr` | Change the greeting. `println` adds the newline. | `Hello, traveler!` |
| `zr examples/tour/05-modules` | Follow `support.units` to `05-modules/src/support/units.zr`. | `120` minutes |
| `zr examples/tour/06-errors.zr` | Pass one seat to take the successful path instead. | `No seats left` |
| `zr examples/tour/07-tasks.zr` | The scheduler returns a completion; `result()` observes its value. | `42` |
| `zr examples/tour/package` | Follow `$tourmath` in `tour.zrp` to `math/math.zrp`. `import("&tourmath")` loads that dependency's entry module. | `42` |

Use `zr check <file>` to compile without running. Use `zr new voyage` to create your own project. The English tour is the source for newcomer examples. For more detail, read the [Chinese language guide](../../docs/wiki/language-guide.md) or the [language reference](../../docs/zr_language_specification.md).
