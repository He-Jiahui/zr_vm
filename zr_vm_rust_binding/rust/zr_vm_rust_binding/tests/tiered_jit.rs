#![cfg(not(target_arch = "wasm32"))]
use std::fs;
use zr_vm_rust_binding::{JitMode, JitOptions, ProjectWorkspace, RunOptions, RuntimeBuilder};
use zr_vm_rust_binding_sys::ZrRustBindingStatus;

#[test]
fn optional_jit_preserves_project_result() -> Result<(), Box<dyn std::error::Error>> {
    let mut runtime = RuntimeBuilder::standard().build()?;
    let dir = tempfile::tempdir()?;
    let project = ProjectWorkspace::scaffold(dir.path().join("tiered"), "tiered")?;
    fs::write(
        project.project_root()?.join("src/main.zr"),
        "fn add(a: int, b: int): int { return a + b; }\n\
         var x = 0; while (x < 100000) { x = add(x, 1); } return x;\n",
    )?;
    for mode in [JitMode::Tiered, JitMode::Quick, JitMode::Off] {
        let result = runtime.set_jit(JitOptions {
            mode,
            ..JitOptions::default()
        });
        if let Err(error) = result {
            assert_ne!(mode, JitMode::Off);
            assert_eq!(
                error.status,
                ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_UNSUPPORTED
            );
            assert!(std::env::var_os("ZR_TEST_REQUIRE_JIT").is_none());
            continue;
        }
        let value = project.run(&mut runtime, &RunOptions::default())?;
        assert_eq!(value.as_int()?, 100000);
        if mode == JitMode::Off {
            assert!(value.jit_stats().is_err());
        } else {
            let stats = value.jit_stats()?;
            assert!(stats.interpreted_instructions > 0 && stats.submitted[0] > 0);
            assert_eq!(
                stats.tier_instructions.iter().sum::<u64>(),
                stats.native_instructions
            );
            if mode == JitMode::Quick {
                assert_eq!(stats.calls[1], 0);
            }
        }
    }
    Ok(())
}
