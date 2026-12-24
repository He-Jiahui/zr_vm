//! Runs the safe binding in a wasm32-unknown-unknown module, as an engine in a page would.
//! `browser_binding_test.js` connects the VM and calls these exports.

use std::cell::RefCell;
use std::sync::atomic::{AtomicUsize, Ordering::SeqCst};
use std::sync::Arc;

use zr_vm_rust_binding::{
    browser, CallBudget, CallTermination, CompileOptions, Error, ExecutionMode, FunctionBuilder,
    ModuleBuilder, NativeModule, ProjectSession, ProjectWorkspace, PrototypeType, RunOptions,
    RuntimeBuilder, TypeBuilder, Value, ValueKind,
};

const PROJECT: &str = "/browser/game.zrp";
/// Longer than the bridge's argument stack.
const LONG_TEXT: usize = 200_000;

thread_local! {
    static MESSAGE: RefCell<String> = const { RefCell::new(String::new()) };
    static BENCH: RefCell<Option<ProjectSession>> = const { RefCell::new(None) };
}

struct Probe(Arc<AtomicUsize>);

impl Drop for Probe {
    fn drop(&mut self) {
        self.0.fetch_add(1, SeqCst);
    }
}

fn host_module(drops: &Arc<AtomicUsize>) -> Result<NativeModule, Error> {
    let probe = || Probe(Arc::clone(drops));
    let (scale, multiply) = (probe(), probe());
    ModuleBuilder::new("host_demo")
        .documentation("Functions of the page.")
        .add_function(
            FunctionBuilder::new("scale", 1, 1, move |context| {
                let _probe = &scale;
                Value::new_int(context.with_argument(0, |argument| argument.read_int())? * 10)
            })
            .parameter("points", "int", "points to scale")
            .return_type("int"),
        )
        .add_function(
            // A host function that calls the VM again while its own argument is borrowed.
            FunctionBuilder::new("label", 1, 1, |context| {
                assert_eq!(context.module_name()?, "host_demo");
                assert_eq!(context.callable_name()?, "label");
                context.with_argument(0, |argument| {
                    argument.with_str(|text| Value::new_string(&format!("[{text}] ✓")))
                })
            })
            .parameter("text", "string", "text to wrap")
            .return_type("string"),
        )
        .add_function(
            FunctionBuilder::new("measure", 1, 1, |context| {
                let length = context
                    .with_argument(0, |argument| argument.with_str(|text| Ok(text.len())))?;
                Value::new_int(length as i64)
            })
            .parameter("text", "string", "text to measure")
            .return_type("int"),
        )
        .add_function(
            FunctionBuilder::new("refuse", 0, 0, |context| {
                context.check_arity(1, 1)?;
                Value::new_int(0)
            })
            .return_type("int"),
        )
        .add_type(
            TypeBuilder::new("Counter", PrototypeType::Class).add_static_method(
                FunctionBuilder::new("mul", 2, 2, move |context| {
                    let _probe = &multiply;
                    assert_eq!(context.type_name()?.as_deref(), Some("Counter"));
                    let left = context.with_argument(0, |argument| argument.read_int())?;
                    let right = context.with_argument(1, |argument| argument.read_int())?;
                    Value::new_int(left * right)
                })
                .parameter("left", "int", "left operand")
                .parameter("right", "int", "right operand")
                .return_type("int"),
            ),
        )
        .build()
}

fn values() -> Result<(), Error> {
    assert!(Value::new_bool(true)?.as_bool()?);
    assert_eq!(Value::new_int(i64::MIN)?.as_int()?, i64::MIN);
    assert_eq!(Value::new_float(-0.125)?.as_float()?, -0.125);
    assert_eq!(Value::new_string("grün")?.as_string()?, "grün");
    assert_eq!(Value::new_null()?.kind(), ValueKind::Null);
    let mut array = Value::new_array()?;
    array.array_push(&Value::new_int(7)?)?;
    assert_eq!(array.array_len()?, 1);
    assert_eq!(array.array_get(0)?.as_int()?, 7);
    let mut object = Value::new_object()?;
    object.object_set("items", &array)?;
    assert_eq!(object.object_get("items")?.array_len()?, 1);
    let wrong = Value::new_string("text")?
        .as_int()
        .expect_err("a string isn't an int");
    assert!(!wrong.message.is_empty());
    Ok(())
}

fn project() -> Result<(), Error> {
    let missing = ProjectWorkspace::open("/browser/missing.zrp").err();
    let status = missing
        .map(|error| format!("{:?}", error.status))
        .unwrap_or_default();
    assert!(status.ends_with("NOT_FOUND"), "{status}");

    browser::write_file(PROJECT, include_bytes!("../project/game.zrp"))?;
    browser::write_file(
        "/browser/src/main.zr",
        include_bytes!("../project/src/main.zr"),
    )?;
    let drops = Arc::new(AtomicUsize::new(0));
    let mut runtime = RuntimeBuilder::standard().build()?;
    let registration = runtime.register_native_module(host_module(&drops)?)?;
    let workspace = ProjectWorkspace::open(PROJECT)?;
    assert_eq!(workspace.entry_module()?, "main");
    let options = CompileOptions {
        emit_intermediate: false,
        incremental: false,
    };
    assert_eq!(workspace.compile(&mut runtime, &options)?.compiled, 1);

    let binary = RunOptions {
        execution_mode: ExecutionMode::Binary,
        ..RunOptions::default()
    };
    let mut session = workspace.start_session(&mut runtime, &binary)?;
    let five = [Value::new_int(5)?];
    for expected in ["[frame 1 score 50] ✓", "[frame 2 score 50] ✓"] {
        assert_eq!(
            session
                .call_module_export("main", "update", &five)?
                .as_string()?,
            expected
        );
    }
    assert_eq!(
        session
            .call_module_export("main", "twice", &five)?
            .as_int()?,
        10
    );
    let long = [Value::new_string(&"x".repeat(LONG_TEXT))?];
    let measured = session
        .call_module_export("main", "measure", &long)?
        .as_int()?;
    assert_eq!(measured, LONG_TEXT as i64);

    // Errors and stopped scripts come back as values, and the session goes on.
    assert!(session.call_module_export("main", "refuse", &[]).is_err());
    let budget = CallBudget {
        max_instructions: Some(100_000),
        ..CallBudget::default()
    };
    let stopped = session.call_module_export_with_budget("main", "spin", &[], &budget);
    let stopped = stopped.err().expect("an endless loop must stop");
    assert_eq!(stopped.termination, Some(CallTermination::InstructionLimit));
    assert!(stopped.usage.executed_instructions >= 100_000);
    let after = session.call_module_export("main", "update", &five)?;
    assert_eq!(after.as_string()?, "[frame 3 score 50] ✓");

    drop((after, five, long, session, workspace));
    assert_eq!(
        drops.load(SeqCst),
        0,
        "the VM still owns the host functions"
    );
    drop(registration);
    drop(runtime);
    assert_eq!(drops.load(SeqCst), 2, "each host function is released once");
    Ok(())
}

/// Leaves the message for the page and returns its address; the length is separate.
fn report(result: Result<(), Error>) -> bool {
    let error = result
        .err()
        .map(|error| error.to_string())
        .unwrap_or_default();
    let passed = error.is_empty();
    MESSAGE.with(|message| *message.borrow_mut() = error);
    passed
}

#[no_mangle]
pub extern "C" fn message() -> *const u8 {
    MESSAGE.with(|message| message.borrow().as_ptr())
}

#[no_mangle]
pub extern "C" fn message_length() -> usize {
    MESSAGE.with(|message| message.borrow().len())
}

#[no_mangle]
pub extern "C" fn connected() -> bool {
    browser::is_connected()
}

/// The page reads the panic text after the trap.
#[no_mangle]
pub extern "C" fn run() -> bool {
    std::panic::set_hook(Box::new(|panic| {
        MESSAGE.with(|message| *message.borrow_mut() = panic.to_string());
    }));
    report(values().and_then(|()| project()))
}

/// Starts a session whose host functions the timing calls. Uses the files `run` wrote.
#[no_mangle]
pub extern "C" fn prepare_calls() -> bool {
    report((|| {
        let mut runtime = RuntimeBuilder::standard().build()?;
        let registration = runtime.register_native_module(host_module(&Arc::default())?)?;
        let binary = RunOptions {
            execution_mode: ExecutionMode::Binary,
            ..RunOptions::default()
        };
        let session = ProjectWorkspace::open(PROJECT)?.start_session(&mut runtime, &binary)?;
        std::mem::forget((registration, runtime));
        BENCH.with(|bench| *bench.borrow_mut() = Some(session));
        Ok(())
    })())
}

/// Calls `host.scale` `count` times from one script function.
#[no_mangle]
pub extern "C" fn script_calls(count: i32) -> bool {
    report(BENCH.with(|bench| {
        let mut bench = bench.borrow_mut();
        let session = bench.as_mut().expect("prepare_calls runs first");
        let total =
            session.call_module_export("main", "calls", &[Value::new_int(count.into())?])?;
        let count = i64::from(count);
        assert_eq!(total.as_int()?, count * (count - 1) / 2 * 10);
        Ok(())
    }))
}
