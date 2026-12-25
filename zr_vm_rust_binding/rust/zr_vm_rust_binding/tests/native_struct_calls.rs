//! A script calls and passes a host struct. Each body also runs as a returned call.
use std::fs;

use zr_vm_rust_binding::*;

fn point() -> NativeModule {
    let field = |value: &Value, name: &str| value.object_get(name).and_then(|v| v.as_float());
    let sum = FunctionBuilder::new("sum", 0, 0, move |context| {
        let this = context.self_value()?.expect("a method has a receiver");
        Value::new_float(field(&this, "x")? + field(&this, "y")?)
    });
    let scaled = FunctionBuilder::new("scaled", 1, 1, move |context| {
        let this = context.self_value()?.expect("a method has a receiver");
        Value::new_float(field(&this, "x")? * context.with_argument(0, |by| by.read_float())?)
    });
    ModuleBuilder::new("host_points")
        .module_version("1.0.0")
        .add_type(
            TypeBuilder::new("Point", PrototypeType::Struct)
                .allow_value_construction(true)
                .field("x", "float", "", 0)
                .field("y", "float", "", 0)
                .add_method(sum.return_type("float"))
                .add_method(scaled.parameter("by", "float", "").return_type("float")),
        )
        .build()
        .unwrap()
}

fn run(body: &str, execution_mode: ExecutionMode) -> Result<f64, String> {
    let temp = tempfile::tempdir().unwrap();
    let workspace = ProjectWorkspace::scaffold(temp.path().join("points"), "points").unwrap();
    let source = format!(
        "let host = import(\"host_points\");
fn sum(p: host.Point): float {{ return p.sum(); }}
fn first(p: host.Point): float {{ return p.x; }}
fn borrowed(p: in host.Point): float {{ return p.x; }}
fn constant(p: host.Point): float {{ return 1.0; }}
fn made(): host.Point {{ var p = init host.Point(); p.x = 3.0; p.y = 4.0; return p; }}
class Reader {{ pub fn read(p: host.Point): float {{ return p.sum(); }} }}
pub fn main(): float {{
    var p = init host.Point();
    p.x = 3.0;
    p.y = 4.0;
    {body}
}}
return 0;
"
    );
    fs::write(
        workspace.project_root().unwrap().join("src/main.zr"),
        source,
    )
    .unwrap();
    let mut runtime = RuntimeBuilder::standard().build().unwrap();
    let _registration = runtime.register_native_module(point()).unwrap();
    workspace
        .compile(&mut runtime, &CompileOptions::default())
        .map_err(|error| format!("compile: {error}"))?;
    let options = RunOptions {
        execution_mode,
        ..RunOptions::default()
    };
    workspace
        .call_module_export(&mut runtime, &options, "main", "main", &[])
        .map_err(|error| format!("run: {error}"))?
        .as_float()
        .map_err(|error| format!("result: {error}"))
}

#[test]
fn a_returned_call_gives_what_the_same_call_gives_through_a_local() {
    let calls = [
        ("p.sum()", 7.0),
        ("p.scaled(2.0)", 6.0),
        ("sum(p)", 7.0),
        ("first(p)", 3.0),
        ("borrowed(p)", 3.0),
        ("constant(p)", 1.0),
        ("made().sum()", 7.0),
        ("sum(made())", 7.0),
        ("reader.read(p)", 7.0),
        ("callback(p)", 7.0),
    ];
    let mut failures = Vec::new();
    for (call, expected) in calls {
        let setup = if call.starts_with("reader") {
            "let reader = new Reader(); "
        } else if call.starts_with("callback") {
            "let callback = sum; "
        } else {
            ""
        };
        for body in [
            format!("{setup}let result = {call}; return result;"),
            format!("{setup}return {call};"),
        ] {
            for mode in [ExecutionMode::Interp, ExecutionMode::Binary] {
                let result = run(&body, mode);
                if result != Ok(expected) {
                    failures.push(format!("{body} {mode:?}: {result:?}, not {expected}"));
                }
            }
        }
    }
    assert!(failures.is_empty(), "{}", failures.join("\n"));
}
