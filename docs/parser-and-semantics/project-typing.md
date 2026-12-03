# Project typing

Managed project source uses strict typing unless the `.zrp` says `"typing": "gradual"`. An explicit `object` is the dynamic boundary. A value known only as `object` does not implicitly satisfy a native `float` parameter; narrow or cast it at the call site, as in the native numeric pipeline example. Local variables and fields with a specific inferred type still do not need an annotation.

| In strict project source | Result |
| --- | --- |
| `fn id(x) { return x; }` | `strict_parameter_type`; write `x: object` or a more specific type. |
| An unannotated class or struct field whose inferred type is `object` | `strict_field_type`; declare the intended storage contract. |
| `throw 42;` | `strict_throw_type`; throw a non-null standard Error or a subtype. |

In gradual source, `throw` accepts arbitrary payloads. The managed exception runtime wraps a non-Error in `zr.system.exception.Error`; a previously constructed Error keeps its identity. Normalization needs a working exception provider and allocation; failure to construct the wrapper takes the exception-failure path.

The incremental compiler distinguishes strict and gradual source outputs. Changing the setting forces a source recheck. A source-free binary has already passed its producer's compiler; executing it cannot retroactively check absent source. Bare host compiler states without a project retain their historical behavior. StrictNoGC has its own source checker.
