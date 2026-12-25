use std::fs;
use std::io::{Read, Write};
use std::net::TcpStream;

use zr_vm_rust_binding::{
    describe_native_modules, FieldDescriptor, FunctionBuilder, InterfacePublisher, ModuleBuilder,
    NativeModule, PrototypeType, TypeBuilder, Value, INTERFACE_DIRECTORY,
};
use zr_vm_rust_binding_sys::ZrRustBindingStatus;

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

// One test, because the binding keeps its last error in process-global state.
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
