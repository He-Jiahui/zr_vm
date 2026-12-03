use std::ffi::c_void;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use zr_vm_rust_binding::{CompileOptions, ProjectWorkspace, RunOptions, RuntimeBuilder};

extern "C" {
    fn realloc(old: *mut c_void, size: usize) -> *mut c_void;
    fn free(old: *mut c_void);
}
struct Budget {
    calls: AtomicUsize,
    live_blocks: AtomicUsize,
    deny: AtomicBool,
}
static BUDGET: Budget = Budget {
    calls: AtomicUsize::new(0),
    live_blocks: AtomicUsize::new(0),
    deny: AtomicBool::new(false),
};
unsafe extern "C" fn allocate(
    context: *mut c_void,
    old: *mut c_void,
    _: usize,
    size: usize,
    _: i64,
) -> *mut c_void {
    let budget = &*(context as *const Budget);
    if size == 0 {
        if !old.is_null() {
            budget.live_blocks.fetch_sub(1, Ordering::Relaxed);
        }
        free(old);
        return std::ptr::null_mut();
    }
    budget.calls.fetch_add(1, Ordering::Relaxed);
    if budget.deny.load(Ordering::Relaxed) {
        return std::ptr::null_mut();
    }
    let fresh = old.is_null();
    let next = realloc(old, size);
    if fresh && !next.is_null() {
        budget.live_blocks.fetch_add(1, Ordering::Relaxed);
    }
    next
}
#[test]
fn managed_project_uses_host_allocator_for_compile_and_run(
) -> Result<(), Box<dyn std::error::Error>> {
    let temp = tempfile::tempdir()?;
    let workspace = ProjectWorkspace::scaffold(temp.path().join("alloc"), "alloc")?;
    std::fs::write(
        workspace.project_root()?.join("src/main.zr"),
        "return \"retained allocation\";\n",
    )?;
    let mut runtime = unsafe {
        RuntimeBuilder::standard().with_allocator(allocate, &BUDGET as *const Budget as *mut c_void)
    }
    .build()?;
    BUDGET.deny.store(true, Ordering::Relaxed);
    assert!(workspace
        .compile(&mut runtime, &CompileOptions::default())
        .is_err());
    assert!(BUDGET.calls.swap(0, Ordering::Relaxed) > 0);
    assert_eq!(BUDGET.live_blocks.load(Ordering::Relaxed), 0);
    BUDGET.deny.store(false, Ordering::Relaxed);
    workspace.compile(&mut runtime, &CompileOptions::default())?;
    assert_eq!(BUDGET.live_blocks.load(Ordering::Relaxed), 0);
    assert!(BUDGET.calls.swap(0, Ordering::Relaxed) > 0);
    BUDGET.deny.store(true, Ordering::Relaxed);
    assert!(workspace.run(&mut runtime, &RunOptions::default()).is_err());
    assert!(BUDGET.calls.swap(0, Ordering::Relaxed) > 0);
    BUDGET.deny.store(false, Ordering::Relaxed);
    let value = workspace.run(&mut runtime, &RunOptions::default())?;
    drop(runtime);
    assert!(BUDGET.live_blocks.load(Ordering::Relaxed) > 0);
    assert_eq!(value.as_string()?, "retained allocation");
    drop(value);
    assert_eq!(BUDGET.live_blocks.load(Ordering::Relaxed), 0);
    assert!(BUDGET.calls.load(Ordering::Relaxed) > 0);
    Ok(())
}
