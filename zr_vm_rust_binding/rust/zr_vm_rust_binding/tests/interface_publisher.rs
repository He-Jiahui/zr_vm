use std::fs;
use std::io::{Read, Write};
use std::net::TcpStream;

use zr_vm_rust_binding::{
    describe_native_modules, FieldDescriptor, FunctionBuilder, InterfacePublisher, ModuleBuilder,
    NativeModule, PrototypeType, TypeBuilder, Value, INTERFACE_DIRECTORY,
};
use zr_vm_rust_binding_sys::{
    ZrRustBindingErrorInfo, ZrRustBindingStatus, ZrRustBinding_GetLastErrorInfo,
    ZrRustBinding_NativeInterface_Describe,
};

fn world() -> NativeModule {
    let spawn = FunctionBuilder::new("spawn", 1, 1, |_| Value::new_null())
        .parameter("name", "string", "Entity name.")
        .return_type("Entity");
    let parent = FunctionBuilder::new("parent", 0, 0, |_| Value::new_null()).return_type("Entity");
    ModuleBuilder::new("studio.world")
        .module_version("1.0.0")
        .add_function(spawn)
        .add_type(
            TypeBuilder::new("Entity", PrototypeType::Class)
                .extends("Object")
                .implements("Named")
                .add_field(FieldDescriptor::new("name", "string"))
                .add_method(parent),
        )
        .build()
        .unwrap()
}

fn fetch(endpoint: &str) -> String {
    let mut stream = TcpStream::connect(endpoint).unwrap();
    stream.write_all(b"manifest\n").unwrap();
    let mut response = String::new();
    stream.read_to_string(&mut response).unwrap();
    response
}

#[test]
fn an_error_stays_readable_while_other_threads_use_the_binding() {
    let mut text = std::ptr::null_mut();
    let failed = unsafe { ZrRustBinding_NativeInterface_Describe(std::ptr::null(), 1, &mut text) };
    assert_eq!(
        failed,
        ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT
    );
    // A success clears the error of the thread that called.
    std::thread::spawn(|| describe_native_modules([]).map(drop))
        .join()
        .unwrap()
        .unwrap();
    let mut error = std::mem::MaybeUninit::<ZrRustBindingErrorInfo>::zeroed();
    let error = unsafe {
        ZrRustBinding_GetLastErrorInfo(error.as_mut_ptr());
        error.assume_init()
    };
    assert_eq!(error.status, failed);
    assert_ne!(error.message[0], 0);
}

#[test]
fn native_modules_are_described_and_published() {
    let module = world();
    let description = describe_native_modules([&module]).unwrap();
    for expected in [
        r#""name":"studio.world""#,
        r#""extends":"Object""#,
        r#""implements":["Named"]"#,
        r#""fields":[{"name":"name","type_ref":{"type_name":"string"}"#,
        r#""methods":[{"name":"parent""#,
        r#""return_type":{"type_name":"Entity"}"#,
    ] {
        assert!(description.contains(expected), "{expected}\n{description}");
    }
    let repeated = describe_native_modules([&module, &module]).unwrap_err();
    assert_eq!(
        repeated.status,
        ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT
    );
    drop(module);

    let temp = tempfile::tempdir().unwrap();
    let directory = temp.path().join(INTERFACE_DIRECTORY);
    let publisher = InterfacePublisher::start(&directory, &description).unwrap();
    let endpoint = publisher.endpoint().unwrap();
    assert_eq!(
        fs::read_to_string(directory.join("endpoint")).unwrap(),
        endpoint
    );
    assert_eq!(fetch(&endpoint), format!("{description}\n"));

    let empty = describe_native_modules([]).unwrap();
    publisher.update(&empty).unwrap();
    assert_eq!(fetch(&endpoint), format!("{empty}\n"));
    assert!(publisher.update("").is_err());
    drop(publisher);
    assert!(!directory.join("endpoint").exists());
    assert_eq!(
        fs::read_to_string(directory.join("interfaces.json")).unwrap(),
        empty
    );
}
