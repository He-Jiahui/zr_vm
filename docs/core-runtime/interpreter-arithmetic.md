# Interpreter arithmetic errors

Signed integer addition and subtraction are checked. If the mathematical result cannot fit in an `int64`, the interpreter raises a runtime error at the instruction. An enclosing `catch` can handle it and `finally` runs during unwinding. The rule also applies when the compiler fuses a load or a constant with the arithmetic instruction. There is no unchecked mode for signed addition or subtraction.

Integer division truncates toward zero. A zero divisor and signed `INT64_MIN / -1` raise runtime errors. Floating-point division follows IEEE arithmetic: a nonzero finite value divided by signed zero gives signed infinity, and zero divided by zero gives NaN. If a generic arithmetic operator has neither a built-in implementation nor a matching overload, it raises `TypeError`. An overload may still return `null` explicitly.

Native AOT exception handling has separate requirements; see the [AOT exception RFC](aot-eh-a1-catchable-arithmetic-faults-rfc.md).
