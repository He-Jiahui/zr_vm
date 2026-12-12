use std::fs;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, OnceLock};

use zr_vm_rust_binding::{
    CompileOptions, ExecutionMode, FunctionBuilder, GenericParameterDescriptor, ModuleBuilder,
    NativeArgumentKind, ProjectWorkspace, PrototypeType, RunOptions, RuntimeBuilder, TypeBuilder,
    Value, ValueKind,
};
use zr_vm_rust_binding_sys::ZrRustBindingStatus;

struct DropProbe {
    counter: Arc<AtomicUsize>,
}

impl Drop for DropProbe {
    fn drop(&mut self) {
        self.counter.fetch_add(1, Ordering::SeqCst);
    }
}

fn acquire_test_lock() -> MutexGuard<'static, ()> {
    static TEST_LOCK: OnceLock<Mutex<()>> = OnceLock::new();

    // The binding layer still carries process-global C state.
    // Keep Rust tests single-threaded within this test binary.
    TEST_LOCK
        .get_or_init(|| Mutex::new(()))
        .lock()
        .expect("rust binding integration tests should acquire the process-global lock")
}

#[test]
fn native_module_registration_roundtrip() -> Result<(), Box<dyn std::error::Error>> {
    let _guard = acquire_test_lock();
    let temp = tempfile::tempdir()?;
    let root = temp.path().join("native_module_project");
    let workspace = ProjectWorkspace::scaffold(&root, "native_module_project")?;
    let main_source = workspace.project_root()?.join("src").join("main.zr");
    fs::write(
        &main_source,
        concat!(
            "let host = import(\"host_demo\");\n",
            "return host.answer + host.bump(2, 3) + host.Counter.mul(4, 5);\n",
        ),
    )?;

    let function_drop_count = Arc::new(AtomicUsize::new(0));
    let method_drop_count = Arc::new(AtomicUsize::new(0));
    let function_drop_probe = DropProbe {
        counter: Arc::clone(&function_drop_count),
    };
    let method_drop_probe = DropProbe {
        counter: Arc::clone(&method_drop_count),
    };

    let module = ModuleBuilder::new("host_demo")
        .documentation("Host demo module.")
        .module_version("1.0.0")
        .int_constant("answer", 100, "int", "Answer constant.")
        .add_function(
            FunctionBuilder::new("bump", 2, 2, move |context| {
                let _probe = &function_drop_probe;
                assert_eq!(context.module_name()?, "host_demo");
                assert_eq!(context.type_name()?, None);
                assert_eq!(context.callable_name()?, "bump");
                assert_eq!(context.argument_count()?, 2);
                context.check_arity(2, 2)?;
                assert!(context.self_value()?.is_none());

                let left = context.with_argument(0, |argument| argument.read_int())?;
                let right = context.with_argument(1, |argument| argument.read_int())?;
                Value::new_int(left + right)
            })
            .parameter("left", "int", "left operand")
            .parameter("right", "int", "right operand")
            .return_type("int")
            .documentation("Adds two values."),
        )
        .add_type(
            TypeBuilder::new("Counter", PrototypeType::Class)
                .documentation("Host-side native counter helpers.")
                .add_static_method(
                    FunctionBuilder::new("mul", 2, 2, move |context| {
                        let _probe = &method_drop_probe;
                        assert_eq!(context.module_name()?, "host_demo");
                        assert_eq!(context.type_name()?, Some("Counter".to_string()));
                        assert_eq!(context.callable_name()?, "mul");
                        assert_eq!(context.argument_count()?, 2);
                        context.check_arity(2, 2)?;
                        assert!(context.self_value()?.is_none());

                        let left = context.with_argument(0, |argument| argument.read_int())?;
                        let right = context.with_argument(1, |argument| argument.read_int())?;
                        Value::new_int(left * right)
                    })
                    .parameter("left", "int", "left operand")
                    .parameter("right", "int", "right operand")
                    .return_type("int")
                    .documentation("Multiplies two values."),
                ),
        )
        .build()?;

    let mut runtime = RuntimeBuilder::standard().build()?;
    let registration = runtime.register_native_module(module)?;
    let compile = workspace.compile(
        &mut runtime,
        &CompileOptions {
            emit_intermediate: false,
            incremental: false,
        },
    )?;
    assert!(compile.compiled > 0);

    let interp = workspace.run(
        &mut runtime,
        &RunOptions {
            execution_mode: ExecutionMode::Interp,
            ..RunOptions::default()
        },
    )?;
    assert_eq!(interp.as_int()?, 125);
    drop(interp);

    let result = workspace.run(
        &mut runtime,
        &RunOptions {
            execution_mode: ExecutionMode::Binary,
            ..RunOptions::default()
        },
    )?;
    assert_eq!(result.as_int()?, 125);

    drop(result);
    drop(registration);
    assert_eq!(function_drop_count.load(Ordering::SeqCst), 1);
    assert_eq!(method_drop_count.load(Ordering::SeqCst), 1);
    Ok(())
}

#[test]
fn native_function_with_multiple_generic_parameters_registers_and_runs(
) -> Result<(), Box<dyn std::error::Error>> {
    let _guard = acquire_test_lock();
    let temp = tempfile::tempdir()?;
    let root = temp.path().join("native_generic_parameters_project");
    let workspace = ProjectWorkspace::scaffold(&root, "native_generic_parameters_project")?;
    fs::write(
        workspace.project_root()?.join("src").join("main.zr"),
        "let host = import(\"host_generics\"); return host.echo(23, \"tag\");\n",
    )?;

    let module = ModuleBuilder::new("host_generics")
        .module_version("1.0.0")
        .add_function(
            FunctionBuilder::new("echo", 2, 2, |context| {
                Value::new_int(context.with_argument(0, |argument| argument.read_int())?)
            })
            .parameter("value", "T", "value")
            .parameter("tag", "U", "tag")
            .return_type("int")
            .generic_parameter(
                GenericParameterDescriptor::new("T")
                    .constraint("zr.builtin.IEquatable<T>")
                    .documentation("The input type."),
            )
            .generic_parameter(
                GenericParameterDescriptor::new("U")
                    .constraint("zr.builtin.IEquatable<U>")
                    .documentation("The tag type."),
            ),
        )
        .build()?;

    let mut runtime = RuntimeBuilder::standard().build()?;
    let _registration = runtime.register_native_module(module)?;
    workspace.compile(&mut runtime, &CompileOptions::default())?;
    let result = workspace.run(&mut runtime, &RunOptions::default())?;
    assert_eq!(result.as_int()?, 23);
    Ok(())
}

#[test]
fn native_module_registration_drop_waits_for_live_result_handles(
) -> Result<(), Box<dyn std::error::Error>> {
    let _guard = acquire_test_lock();
    let temp = tempfile::tempdir()?;
    let root = temp.path().join("native_module_live_result_project");
    let workspace = ProjectWorkspace::scaffold(&root, "native_module_live_result_project")?;
    let main_source = workspace.project_root()?.join("src").join("main.zr");
    fs::write(
        &main_source,
        concat!(
            "let host = import(\"host_demo\");\n",
            "return host.answer + host.bump(2, 3);\n",
        ),
    )?;

    let function_drop_count = Arc::new(AtomicUsize::new(0));
    let function_drop_probe = DropProbe {
        counter: Arc::clone(&function_drop_count),
    };

    let module = ModuleBuilder::new("host_demo")
        .documentation("Host demo module.")
        .module_version("1.0.0")
        .int_constant("answer", 100, "int", "Answer constant.")
        .add_function(
            FunctionBuilder::new("bump", 2, 2, move |context| {
                let _probe = &function_drop_probe;
                let left = context.with_argument(0, |argument| argument.read_int())?;
                let right = context.with_argument(1, |argument| argument.read_int())?;
                Value::new_int(left + right)
            })
            .parameter("left", "int", "left operand")
            .parameter("right", "int", "right operand")
            .return_type("int")
            .documentation("Adds two values."),
        )
        .build()?;

    let mut runtime = RuntimeBuilder::standard().build()?;
    let registration = runtime.register_native_module(module)?;
    let compile = workspace.compile(
        &mut runtime,
        &CompileOptions {
            emit_intermediate: false,
            incremental: false,
        },
    )?;
    assert!(compile.compiled > 0);

    let result = workspace.run(
        &mut runtime,
        &RunOptions {
            execution_mode: ExecutionMode::Interp,
            ..RunOptions::default()
        },
    )?;

    drop(registration);
    assert_eq!(function_drop_count.load(Ordering::SeqCst), 0);
    assert_eq!(result.as_int()?, 105);

    drop(result);
    assert_eq!(function_drop_count.load(Ordering::SeqCst), 1);
    Ok(())
}

#[test]
fn native_module_reregistration_replaces_active_entry_without_invalidating_live_results(
) -> Result<(), Box<dyn std::error::Error>> {
    let _guard = acquire_test_lock();
    let temp = tempfile::tempdir()?;
    let root = temp.path().join("native_module_overlap_reregister_project");
    let workspace = ProjectWorkspace::scaffold(&root, "native_module_overlap_reregister_project")?;
    let main_source = workspace.project_root()?.join("src").join("main.zr");
    fs::write(
        &main_source,
        concat!(
            "let host = import(\"host_demo\");\n",
            "return host.bump(0, 0);\n",
        ),
    )?;

    let build_module = |answer: i64, counter: Arc<AtomicUsize>| {
        let probe = DropProbe { counter };
        ModuleBuilder::new("host_demo")
            .documentation("Host demo module.")
            .module_version("1.0.0")
            .add_function(
                FunctionBuilder::new("bump", 2, 2, move |context| {
                    let _probe = &probe;
                    context.check_arity(2, 2)?;
                    Value::new_int(answer)
                })
                .parameter("left", "int", "left operand")
                .parameter("right", "int", "right operand")
                .return_type("int")
                .documentation("Returns the active registration generation."),
            )
            .build()
    };

    let first_drop_count = Arc::new(AtomicUsize::new(0));
    let second_drop_count = Arc::new(AtomicUsize::new(0));

    let mut runtime = RuntimeBuilder::standard().build()?;
    let first_registration =
        runtime.register_native_module(build_module(100, Arc::clone(&first_drop_count))?)?;
    let compile = workspace.compile(
        &mut runtime,
        &CompileOptions {
            emit_intermediate: false,
            incremental: false,
        },
    )?;
    assert!(compile.compiled > 0);

    let first_result = workspace.run(
        &mut runtime,
        &RunOptions {
            execution_mode: ExecutionMode::Interp,
            ..RunOptions::default()
        },
    )?;
    assert_eq!(first_result.as_int()?, 100);

    drop(first_registration);
    assert_eq!(first_drop_count.load(Ordering::SeqCst), 0);

    let second_registration =
        runtime.register_native_module(build_module(250, Arc::clone(&second_drop_count))?)?;
    let second_result = workspace.run(
        &mut runtime,
        &RunOptions {
            execution_mode: ExecutionMode::Interp,
            ..RunOptions::default()
        },
    )?;
    assert_eq!(second_result.as_int()?, 250);

    assert_eq!(first_result.as_int()?, 100);
    drop(first_result);
    assert_eq!(first_drop_count.load(Ordering::SeqCst), 1);
    assert_eq!(second_drop_count.load(Ordering::SeqCst), 0);

    drop(second_registration);
    assert_eq!(second_drop_count.load(Ordering::SeqCst), 0);
    assert_eq!(second_result.as_int()?, 250);

    drop(second_result);
    assert_eq!(second_drop_count.load(Ordering::SeqCst), 1);
    Ok(())
}

#[test]
fn native_module_registration_drop_allows_re_registration() -> Result<(), Box<dyn std::error::Error>>
{
    let _guard = acquire_test_lock();
    let temp = tempfile::tempdir()?;
    let root = temp.path().join("native_module_reregister_project");
    let workspace = ProjectWorkspace::scaffold(&root, "native_module_reregister_project")?;
    let main_source = workspace.project_root()?.join("src").join("main.zr");
    fs::write(
        &main_source,
        concat!(
            "let host = import(\"host_demo\");\n",
            "return host.answer;\n",
        ),
    )?;

    let build_module = |answer| {
        ModuleBuilder::new("host_demo")
            .documentation("Host demo module.")
            .module_version("1.0.0")
            .int_constant("answer", answer, "int", "Answer constant.")
            .build()
    };

    let mut runtime = RuntimeBuilder::standard().build()?;
    let first_registration = runtime.register_native_module(build_module(100)?)?;

    let duplicate_error = match runtime.register_native_module(build_module(200)?) {
        Ok(_) => panic!("duplicate native module registration should fail"),
        Err(error) => error,
    };
    assert_eq!(
        duplicate_error.status,
        ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_ALREADY_EXISTS
    );
    assert!(
        duplicate_error
            .message
            .contains("native module already registered on runtime")
            || duplicate_error.message.contains("ALREADY_EXISTS")
    );

    let compile = workspace.compile(
        &mut runtime,
        &CompileOptions {
            emit_intermediate: false,
            incremental: false,
        },
    )?;
    assert!(compile.compiled > 0);

    let first_interp = workspace.run(
        &mut runtime,
        &RunOptions {
            execution_mode: ExecutionMode::Interp,
            ..RunOptions::default()
        },
    )?;
    assert_eq!(first_interp.as_int()?, 100);
    drop(first_interp);

    let first_binary = workspace.run(
        &mut runtime,
        &RunOptions {
            execution_mode: ExecutionMode::Binary,
            ..RunOptions::default()
        },
    )?;
    assert_eq!(first_binary.as_int()?, 100);
    drop(first_binary);

    drop(first_registration);

    let second_registration = runtime.register_native_module(build_module(250)?)?;

    let second_interp = workspace.run(
        &mut runtime,
        &RunOptions {
            execution_mode: ExecutionMode::Interp,
            ..RunOptions::default()
        },
    )?;
    assert_eq!(second_interp.as_int()?, 250);
    drop(second_interp);

    let second_binary = workspace.run(
        &mut runtime,
        &RunOptions {
            execution_mode: ExecutionMode::Binary,
            ..RunOptions::default()
        },
    )?;
    assert_eq!(second_binary.as_int()?, 250);
    drop(second_binary);
    drop(second_registration);
    Ok(())
}

#[test]
fn native_module_unregistration_removes_visibility_from_run_and_export_paths(
) -> Result<(), Box<dyn std::error::Error>> {
    let _guard = acquire_test_lock();
    let temp = tempfile::tempdir()?;
    let root = temp.path().join("native_module_unregister_project");
    let workspace = ProjectWorkspace::scaffold(&root, "native_module_unregister_project")?;
    let main_source = workspace.project_root()?.join("src").join("main.zr");
    fs::write(
        &main_source,
        concat!(
            "let host = import(\"host_demo\");\n",
            "\n",
            "pub fn replay(): int {\n",
            "    return host.answer + host.bump(2, 3);\n",
            "}\n",
            "\n",
            "return replay();\n",
        ),
    )?;

    let call_count = Arc::new(AtomicUsize::new(0));
    let callback_calls = Arc::clone(&call_count);
    let module = ModuleBuilder::new("host_demo")
        .documentation("Host demo module.")
        .module_version("1.0.0")
        .int_constant("answer", 100, "int", "Answer constant.")
        .add_function(
            FunctionBuilder::new("bump", 2, 2, move |context| {
                callback_calls.fetch_add(1, Ordering::SeqCst);
                let left = context.with_argument(0, |argument| argument.read_int())?;
                let right = context.with_argument(1, |argument| argument.read_int())?;
                Value::new_int(left + right)
            })
            .parameter("left", "int", "left operand")
            .parameter("right", "int", "right operand")
            .return_type("int")
            .documentation("Adds two values."),
        )
        .build()?;

    let mut runtime = RuntimeBuilder::standard().build()?;
    let registration = runtime.register_native_module(module)?;
    let compile = workspace.compile(
        &mut runtime,
        &CompileOptions {
            emit_intermediate: false,
            incremental: false,
        },
    )?;
    assert!(compile.compiled > 0);

    let interp = workspace.run(
        &mut runtime,
        &RunOptions {
            execution_mode: ExecutionMode::Interp,
            ..RunOptions::default()
        },
    )?;
    assert_eq!(interp.as_int()?, 105);
    drop(interp);

    let binary = workspace.run(
        &mut runtime,
        &RunOptions {
            execution_mode: ExecutionMode::Binary,
            ..RunOptions::default()
        },
    )?;
    assert_eq!(binary.as_int()?, 105);
    drop(binary);

    let export = workspace.call_module_export(
        &mut runtime,
        &RunOptions::default(),
        "main",
        "replay",
        &[],
    )?;
    assert_eq!(export.as_int()?, 105);
    drop(export);

    // call_module_export loads `main` before resolving exports. The current
    // CLI module-run path evaluates this fixture's top-level replay twice
    // before the explicit `replay` export call.
    assert_eq!(call_count.load(Ordering::SeqCst), 5);
    drop(registration);

    let interp_error = match workspace.run(
        &mut runtime,
        &RunOptions {
            execution_mode: ExecutionMode::Interp,
            ..RunOptions::default()
        },
    ) {
        Ok(_) => panic!("interp run should fail after native module unregister"),
        Err(error) => error,
    };
    assert_eq!(
        interp_error.status,
        ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_RUNTIME_ERROR
    );
    assert!(
        interp_error.message.contains("failed to run project")
            || interp_error.message.contains("RUNTIME_ERROR")
    );
    assert_eq!(call_count.load(Ordering::SeqCst), 5);

    let binary_error = match workspace.run(
        &mut runtime,
        &RunOptions {
            execution_mode: ExecutionMode::Binary,
            ..RunOptions::default()
        },
    ) {
        Ok(_) => panic!("binary run should fail after native module unregister"),
        Err(error) => error,
    };
    assert_eq!(
        binary_error.status,
        ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_RUNTIME_ERROR
    );
    assert!(
        binary_error.message.contains("failed to run project")
            || binary_error.message.contains("RUNTIME_ERROR")
    );
    assert_eq!(call_count.load(Ordering::SeqCst), 5);

    let export_error = match workspace.call_module_export(
        &mut runtime,
        &RunOptions::default(),
        "main",
        "replay",
        &[],
    ) {
        Ok(_) => panic!("call_module_export should fail after native module unregister"),
        Err(error) => error,
    };
    assert_eq!(
        export_error.status,
        ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_RUNTIME_ERROR
    );
    assert!(
        export_error
            .message
            .contains("failed to prepare project runtime for export call")
            || export_error
                .message
                .contains("failed to load project entry for export call")
            || export_error
                .message
                .contains("failed to call module export main.replay")
            || export_error.message.contains("RUNTIME_ERROR")
    );
    assert_eq!(call_count.load(Ordering::SeqCst), 5);
    Ok(())
}

#[test]
fn native_argument_views_borrow_string_and_read_scalars_without_owned_values(
) -> Result<(), Box<dyn std::error::Error>> {
    let _guard = acquire_test_lock();
    let temp = tempfile::tempdir()?;
    let root = temp.path().join("native_argument_view_project");
    let workspace = ProjectWorkspace::scaffold(&root, "native_argument_view_project")?;
    let main_source = workspace.project_root()?.join("src").join("main.zr");
    fs::write(
        &main_source,
        concat!(
            "let host = import(\"host_demo\");\n",
            "return host.inspect(\"visitor\", 12);\n",
        ),
    )?;

    let module = ModuleBuilder::new("host_demo")
        .documentation("Borrowed native argument-view fixture.")
        .module_version("1.0.0")
        .add_function(
            FunctionBuilder::new("inspect", 2, 2, |context| {
                let string_length = context.with_argument(0, |argument| {
                    assert_eq!(argument.kind()?, NativeArgumentKind::String);
                    argument.with_str(|value| {
                        assert_eq!(value, "visitor");
                        Ok(value.len() as i64)
                    })
                })?;
                let suffix = context.with_argument(1, |argument| {
                    assert_eq!(argument.kind()?, NativeArgumentKind::Int);
                    argument.read_int()
                })?;
                Value::new_int(string_length + suffix)
            })
            .parameter("name", "string", "borrowed string argument")
            .parameter("suffix", "int", "direct scalar argument")
            .return_type("int")
            .documentation("Reads guest inputs through non-escaping views."),
        )
        .build()?;

    let mut runtime = RuntimeBuilder::standard().build()?;
    let _registration = runtime.register_native_module(module)?;
    let compile = workspace.compile(
        &mut runtime,
        &CompileOptions {
            emit_intermediate: false,
            incremental: false,
        },
    )?;
    assert!(compile.compiled > 0);

    let interp = workspace.run(
        &mut runtime,
        &RunOptions {
            execution_mode: ExecutionMode::Interp,
            ..RunOptions::default()
        },
    )?;
    assert_eq!(interp.as_int()?, 19);
    drop(interp);

    let binary = workspace.run(
        &mut runtime,
        &RunOptions {
            execution_mode: ExecutionMode::Binary,
            ..RunOptions::default()
        },
    )?;
    assert_eq!(binary.as_int()?, 19);
    Ok(())
}

#[test]
fn native_argument_views_read_byte_arrays_by_length_and_checked_index(
) -> Result<(), Box<dyn std::error::Error>> {
    let _guard = acquire_test_lock();
    let temp = tempfile::tempdir()?;
    let root = temp.path().join("native_argument_byte_view_project");
    let workspace = ProjectWorkspace::scaffold(&root, "native_argument_byte_view_project")?;
    let main_source = workspace.project_root()?.join("src").join("main.zr");
    fs::write(
        &main_source,
        concat!(
            "let host = import(\"host_demo\");\n",
            "var bytes: int[4] = [7, 0, 128, 255];\n",
            "return host.checksum(bytes);\n",
        ),
    )?;

    let module = ModuleBuilder::new("host_demo")
        .documentation("Borrowed native byte-array fixture.")
        .module_version("1.0.0")
        .add_function(
            FunctionBuilder::new("checksum", 1, 1, |context| {
                let checksum = context.with_argument(0, |argument| {
                    assert_eq!(argument.kind()?, NativeArgumentKind::Array);
                    assert_eq!(argument.byte_len()?, 4);
                    let mut total = 0i64;
                    for index in 0..argument.byte_len()? {
                        total += i64::from(argument.byte_at(index)?);
                    }
                    Ok(total)
                })?;
                Value::new_int(checksum)
            })
            .parameter("bytes", "int[4]", "borrowed byte-array argument")
            .return_type("int")
            .documentation("Reads byte arguments without materializing an owned vector."),
        )
        .build()?;

    let mut runtime = RuntimeBuilder::standard().build()?;
    let _registration = runtime.register_native_module(module)?;
    let compile = workspace.compile(
        &mut runtime,
        &CompileOptions {
            emit_intermediate: false,
            incremental: false,
        },
    )?;
    assert!(compile.compiled > 0);

    let result = workspace.run(
        &mut runtime,
        &RunOptions {
            execution_mode: ExecutionMode::Interp,
            ..RunOptions::default()
        },
    )?;
    assert_eq!(result.as_int()?, 390);
    Ok(())
}

#[test]
fn native_argument_string_visitor_panic_is_contained_and_cleanup_allows_a_second_read(
) -> Result<(), Box<dyn std::error::Error>> {
    let _guard = acquire_test_lock();
    let temp = tempfile::tempdir()?;
    let root = temp.path().join("native_argument_panic_project");
    let workspace = ProjectWorkspace::scaffold(&root, "native_argument_panic_project")?;
    let main_source = workspace.project_root()?.join("src").join("main.zr");
    fs::write(
        &main_source,
        concat!(
            "let host = import(\"host_demo\");\n",
            "return host.recover_after_panic(\"still-rooted\");\n",
        ),
    )?;

    let module = ModuleBuilder::new("host_demo")
        .documentation("Native argument-view panic containment fixture.")
        .module_version("1.0.0")
        .add_function(
            FunctionBuilder::new("recover_after_panic", 1, 1, |context| {
                let panic_error = context
                    .with_argument(0, |argument| {
                        argument.with_str(|_value| -> Result<(), zr_vm_rust_binding::Error> {
                            panic!("native string visitor panic must not cross the C boundary")
                        })
                    })
                    .expect_err("visitor panic must become an internal binding error");
                assert_eq!(
                    panic_error.status,
                    ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_INTERNAL_ERROR
                );
                assert!(panic_error.message.contains("visitor panicked"));

                let length = context.with_argument(0, |argument| {
                    argument.with_str(|value| Ok(value.len() as i64))
                })?;
                Value::new_int(length)
            })
            .parameter("value", "string", "string visited across a contained panic")
            .return_type("int")
            .documentation("Verifies native argument visitor cleanup after panic."),
        )
        .build()?;

    let mut runtime = RuntimeBuilder::standard().build()?;
    let _registration = runtime.register_native_module(module)?;
    let compile = workspace.compile(
        &mut runtime,
        &CompileOptions {
            emit_intermediate: false,
            incremental: false,
        },
    )?;
    assert!(compile.compiled > 0);

    let result = workspace.run(
        &mut runtime,
        &RunOptions {
            execution_mode: ExecutionMode::Interp,
            ..RunOptions::default()
        },
    )?;
    assert_eq!(result.as_int()?, "still-rooted".len() as i64);
    Ok(())
}

#[test]
fn invalid_native_function_descriptor_returns_error() {
    let _guard = acquire_test_lock();
    let error = match ModuleBuilder::new("invalid_demo")
        .add_function(FunctionBuilder::new("bad", 2, 1, |_context| {
            Value::new_null()
        }))
        .build()
    {
        Ok(_) => panic!("invalid arity should fail"),
        Err(error) => error,
    };

    assert_eq!(
        error.status,
        ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_INTERNAL_ERROR
    );
}

// A guest `uint` crosses the C ABI as an integer, but both safe readers only
// produce `i64`. Values above `i64::MAX` must surface as errors, not as the
// wrapped negative number the unchecked cast used to return.
#[test]
fn unsigned_values_beyond_i64_are_rejected_by_as_int_and_read_int(
) -> Result<(), Box<dyn std::error::Error>> {
    let _guard = acquire_test_lock();
    let temp = tempfile::tempdir()?;
    let root = temp.path().join("unsigned_int_read_project");
    let workspace = ProjectWorkspace::scaffold(&root, "unsigned_int_read_project")?;
    fs::write(
        workspace.project_root()?.join("src").join("main.zr"),
        concat!(
            "let host = import(\"unsigned_host\");\n",
            "pub fn largestSigned(): uint { return <uint> 9223372036854775807; }\n",
            "pub fn largestUnsigned(): uint { return <uint> -1; }\n",
            "pub fn observeLargestSigned(): int { return host.observe(largestSigned()); }\n",
            "pub fn observeLargestUnsigned(): int { return host.observe(largestUnsigned()); }\n",
            "return 0;\n",
        ),
    )?;

    let observed = Arc::new(Mutex::new(Vec::new()));
    let sink = Arc::clone(&observed);
    let module = ModuleBuilder::new("unsigned_host")
        .documentation("Unsigned argument-view read fixture.")
        .module_version("1.0.0")
        .add_function(
            FunctionBuilder::new("observe", 1, 1, move |context| {
                // Record the read outcome and still return normally, so the
                // assertions below see `read_int` itself rather than how the
                // VM reports a failed native callback.
                let read = context.with_argument(0, |argument| {
                    assert_eq!(argument.kind()?, NativeArgumentKind::Int);
                    Ok(argument.read_int())
                })?;
                sink.lock().unwrap().push(read);
                Value::new_int(0)
            })
            .parameter("value", "uint", "unsigned value read through the view")
            .return_type("int")
            .documentation("Records how the argument view reads an unsigned value."),
        )
        .build()?;

    let mut runtime = RuntimeBuilder::standard().build()?;
    let _registration = runtime.register_native_module(module)?;
    let mut session = workspace.start_session(&mut runtime, &RunOptions::default())?;

    let largest_signed = session.call_module_export("main", "largestSigned", &[])?;
    assert_eq!(largest_signed.as_int()?, i64::MAX);

    let largest_unsigned = session.call_module_export("main", "largestUnsigned", &[])?;
    assert_eq!(largest_unsigned.kind(), ValueKind::Int);
    let error = largest_unsigned
        .as_int()
        .expect_err("u64::MAX must not be read back as -1");
    assert_eq!(
        error.status,
        ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT
    );
    assert!(error.message.contains("does not fit in int64"));

    let accepted = session.call_module_export("main", "observeLargestSigned", &[])?;
    assert_eq!(accepted.as_int()?, 0);
    let rejected = session.call_module_export("main", "observeLargestUnsigned", &[])?;
    assert_eq!(rejected.as_int()?, 0);

    let observed = observed.lock().unwrap();
    assert_eq!(observed.len(), 2);
    assert_eq!(observed[0].as_ref().ok(), Some(&i64::MAX));
    let error = observed[1]
        .as_ref()
        .expect_err("u64::MAX must not reach the callback as -1");
    assert_eq!(
        error.status,
        ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT
    );
    assert!(error.message.contains("does not fit in int64"));
    Ok(())
}

#[test]
fn callback_arity_error_drops_locals_before_script_catch() -> Result<(), Box<dyn std::error::Error>>
{
    let _guard = acquire_test_lock();
    let temp = tempfile::tempdir()?;
    let workspace = ProjectWorkspace::scaffold(&temp.path().join("arity"), "arity")?;
    fs::write(
        workspace.project_root()?.join("src/main.zr"),
        "let host = import(\"arity_host\"); try { return host.check(); } catch (e) { return 42; }",
    )?;
    let drops = Arc::new(AtomicUsize::new(0));
    let counter = Arc::clone(&drops);
    let module = ModuleBuilder::new("arity_host")
        .module_version("1.0.0")
        .add_function(
            FunctionBuilder::new("check", 0, 0, move |context| {
                let _probe = DropProbe {
                    counter: Arc::clone(&counter),
                };
                context.check_arity(1, 1)?;
                Value::new_int(0)
            })
            .return_type("int"),
        )
        .build()?;
    let mut runtime = RuntimeBuilder::standard().build()?;
    let _registration = runtime.register_native_module(module)?;
    let result = workspace.run(&mut runtime, &RunOptions::default())?;
    assert_eq!(result.as_int()?, 42);
    assert_eq!(drops.load(Ordering::SeqCst), 1);
    Ok(())
}

#[test]
fn project_session_preserves_native_callback_denial() -> Result<(), Box<dyn std::error::Error>> {
    let _guard = acquire_test_lock();
    let temp = tempfile::tempdir()?;
    let workspace = ProjectWorkspace::scaffold(temp.path().join("denial"), "denial")?;
    fs::write(
        workspace.project_root()?.join("src/main.zr"),
        r#"let host = import("denial_host");
pub fn deny(): int { return host.deny(); }
pub fn caught(): string {
    try { host.deny(); } catch (e) { return e.message; }
    return "callback unexpectedly succeeded";
}
return 0;"#,
    )?;
    let module = ModuleBuilder::new("denial_host")
        .add_function(
            FunctionBuilder::new("deny", 0, 0, |_| {
                Err(zr_vm_rust_binding::Error::new(
                    ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_RUNTIME_ERROR,
                    "t928-denial-marker",
                ))
            })
            .return_type("int"),
        )
        .build()?;
    let mut runtime = RuntimeBuilder::standard().build()?;
    let _registration = runtime.register_native_module(module)?;
    let mut session = workspace.start_session(&mut runtime, &RunOptions::default())?;
    assert_eq!(
        session
            .call_module_export("main", "caught", &[])?
            .as_string()?,
        "t928-denial-marker"
    );
    let error = session
        .call_module_export("main", "deny", &[])
        .err()
        .expect("native callback must deny");
    assert_eq!(
        error.status,
        ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_RUNTIME_ERROR
    );
    assert!(error.message.contains("t928-denial-marker"), "{error}");
    assert!(
        !error
            .message
            .contains("execution safepoint poll failed: invalid-function"),
        "{error}"
    );
    Ok(())
}

#[test]
fn nested_native_module_denial_leaves_project_session_callable(
) -> Result<(), Box<dyn std::error::Error>> {
    let _guard = acquire_test_lock();
    let temp = tempfile::tempdir()?;
    let workspace = ProjectWorkspace::scaffold(temp.path().join("probe"), "probe")?;
    fs::write(
        workspace.project_root()?.join("src/main.zr"),
        r#"let math = import("probe.math");
 pub fn value(): float { return math.round(-1.5); }
 pub fn caught(): string { try { math.round(-1.5); } catch (e) { return e.message; } return "not denied"; }
 pub fn alive(): int { return 42; }
 return 0;"#,
    )?;
    let module = ModuleBuilder::new("probe.math")
        .add_function(
            FunctionBuilder::new("round", 1, 1, |_| {
                Err(zr_vm_rust_binding::Error::new(
                    ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_INTERNAL_ERROR,
                    "denied math.scalar",
                ))
            })
            .parameter("x", "float", "")
            .return_type("float"),
        )
        .build()?;
    let mut runtime = RuntimeBuilder::standard().build()?;
    let _registration = runtime.register_native_module(module)?;
    let mut session = workspace.start_session(&mut runtime, &RunOptions::default())?;
    let error = session
        .call_module_export("main", "value", &[])
        .err()
        .expect("native callback must deny");
    assert!(error.message.contains("denied math.scalar"), "{error}");
    assert_eq!(
        session
            .call_module_export("main", "caught", &[])?
            .as_string()?,
        "denied math.scalar"
    );
    assert_eq!(
        session.call_module_export("main", "alive", &[])?.as_int()?,
        42
    );
    Ok(())
}
