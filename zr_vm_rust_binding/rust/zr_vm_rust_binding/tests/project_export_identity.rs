use std::fs;
use zr_vm_rust_binding::{CompileOptions, ProjectWorkspace, RunOptions, RuntimeBuilder};

#[test]
fn nested_imports_and_host_exports_share_one_initialization(
) -> Result<(), Box<dyn std::error::Error>> {
    let dir = tempfile::tempdir()?;
    let ws = ProjectWorkspace::scaffold(dir.path().join("identity"), "identity")?;
    let src = ws.project_root()?.join("src");
    // Neither caller is in the entry graph. The first host call loads the writer
    // and imports shared state; the other module and the host must see its write.
    for (path, text) in [
        ("main.zr", "pub fn noop():int {return 0;}"),
        ("state/shared.zr", "class Counter {pub static var n:int=0;}\npub fn bump():int {Counter.n=Counter.n+1;return Counter.n;}\npub fn read():int {return Counter.n;}"),
        ("parts/first/writer.zr", "let counter=import(\"state.shared\");\npub fn advance():int{return counter.bump();}"),
        ("parts/second/reader.zr", "let counter=import(\"state.shared\");\npub fn observe():int{return counter.read();}"),
    ] {
        let file = src.join(path);
        fs::create_dir_all(file.parent().unwrap())?;
        fs::write(file, text)?;
    }
    let mut runtime = RuntimeBuilder::standard().build()?;
    ws.compile(&mut runtime, &CompileOptions::default())?;
    let mut session = ws.start_session(&mut runtime, &RunOptions::default())?;
    assert_eq!(
        session
            .call_module_export("parts.first.writer", "advance", &[])?
            .as_int()?,
        1
    );
    assert_eq!(
        session
            .call_module_export("parts.second.reader", "observe", &[])?
            .as_int()?,
        1
    );
    // Both consumers have loaded. Cached exports keep working without either kind of artifact.
    fs::remove_file(src.join("state/shared.zr"))?;
    let binary = ws.project_root()?.join("bin/state/shared.zro");
    if binary.exists() {
        fs::remove_file(binary)?;
    }
    for (module, export, expected) in [
        ("state.shared", "read", 1),
        ("state/shared", "read", 1),
        ("parts/first/writer", "advance", 2),
        ("parts.second.reader", "observe", 2),
    ] {
        assert_eq!(
            session.call_module_export(module, export, &[])?.as_int()?,
            expected,
            "{module}::{export}"
        );
    }
    Ok(())
}
