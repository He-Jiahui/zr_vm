//! Setup that only a browser build needs. See `zr_vm_rust_binding_sys/src/web/mod.rs`.

use crate::{sys, Error};

/// Whether the page has connected the VM module. Check it before the first VM call; without
/// a connected module every call throws in JavaScript.
pub fn is_connected() -> bool {
    sys::ZrVmBrowser_IsConnected()
}

/// Puts a project or `.zro` file into the VM's in-memory file system, where
/// `ProjectWorkspace::open` finds it. Parent directories are created.
pub fn write_file(path: &str, bytes: &[u8]) -> Result<(), Error> {
    let status = sys::ZrVmBrowser_WriteFile(path, bytes);
    if status == sys::ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_OK {
        Ok(())
    } else {
        Err(Error::new(
            status,
            format!("could not write {path} for the VM"),
        ))
    }
}
