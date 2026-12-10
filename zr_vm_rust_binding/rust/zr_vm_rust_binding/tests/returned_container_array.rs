use zr_vm_rust_binding::{ProjectWorkspace, RunOptions, RuntimeBuilder, Value, ValueKind};
use zr_vm_rust_binding_sys::ZrRustBindingStatus::{
    ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT, ZR_RUST_BINDING_STATUS_NOT_FOUND,
};

#[test]
fn exported_container_array_is_readable_without_retyping_plain_objects(
) -> Result<(), Box<dyn std::error::Error>> {
    let dir = tempfile::tempdir()?;
    let ws = ProjectWorkspace::scaffold(dir.path().join("arrays"), "arrays")?;
    std::fs::write(
        ws.project_root()?.join("src/main.zr"),
        r#"module main;
let c = import("zr.container");
class Lookalike { pub var length: int = 1; pub @constructor() {} }
pub fn bytes(): c.Array<uint> { var a = new c.Array<uint>(); a.add(<uint>255); return a; }
pub fn plain(): Lookalike { return new Lookalike(); }
pub fn append(a: c.Array<uint>): int { a.add(<uint>12); return a.length; }
return 0;"#,
    )?;
    let mut runtime = RuntimeBuilder::standard().build()?;
    let mut session = ws.start_session(&mut runtime, &RunOptions::default())?;
    let mut bytes = session.call_module_export("main", "bytes", &[])?;
    assert_eq!(bytes.kind(), ValueKind::Array);
    assert_eq!(bytes.array_len()?, 1);
    assert_eq!(bytes.array_get(0)?.as_int()?, 255);
    assert_eq!(
        bytes.array_get(1).err().unwrap().status,
        ZR_RUST_BINDING_STATUS_NOT_FOUND
    );
    assert_eq!(
        bytes.array_push(&Value::new_int(12)?).unwrap_err().status,
        ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT
    );
    assert_eq!(
        session
            .call_module_export("main", "append", std::slice::from_ref(&bytes))?
            .as_int()?,
        2
    );
    assert_eq!(bytes.array_get(1)?.as_int()?, 12);
    let plain = session.call_module_export("main", "plain", &[])?;
    assert_eq!(plain.kind(), ValueKind::Object);
    assert_eq!(
        plain.array_len().unwrap_err().status,
        ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT
    );
    Ok(())
}
