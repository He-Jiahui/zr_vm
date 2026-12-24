//! The C API on `wasm32-unknown-unknown`, where the VM runs as a separate Emscripten module.
//!
//! The two modules have their own memories. Handles are pointers into the VM's memory and
//! pass through unchanged. Everything else a call points at is copied into the VM before
//! the call and copied back after it. Structures need no conversion beyond their pointers,
//! because both sides use the wasm32 C layout.
//!
//! `web/zr_vm_browser.js` supplies the imports. The page loads the VM module and calls
//! `connect` before Rust uses this API.

use crate::*;

mod callbacks;
mod frame;
mod native_modules;
mod projects;
mod values;

pub use native_modules::*;
pub use projects::*;
pub use values::*;

/// Declares the imported VM functions and the wrappers that copy their arguments. The word
/// after `as` is `raw` for a value that needs no copy, or the `Frame` method that copies it.
macro_rules! bridge {
    ($($name:ident($($arg:ident: $ty:ty as $kind:ident $([$extra:expr])?),* $(,)?) $(-> $ret:ty)?;)*) => {
        mod imports {
            use super::*;

            #[link(wasm_import_module = "./zr_vm_browser.js")]
            extern "C" {
                $(pub fn $name($($arg: $crate::web::bridge_type!($kind, $ty)),*) $(-> $ret)?;)*
            }
        }

        $(
            /// # Safety
            /// The same rules as the C function of this name.
            #[allow(unused_mut)]
            pub unsafe fn $name($($arg: $ty),*) $(-> $ret)? {
                let mut frame = $crate::web::frame::Frame::new();
                let result = imports::$name(
                    $($crate::web::bridge_argument!(frame, $kind, $arg $(, $extra)?)),*
                );
                frame.finish($crate::web::frame::Outcome::succeeded(&result));
                result
            }
        )*
    };
}

macro_rules! bridge_type {
    (raw, $ty:ty) => {
        $ty
    };
    ($kind:ident, $ty:ty) => {
        u32
    };
}

macro_rules! bridge_argument {
    ($frame:ident, raw, $value:expr) => { $value };
    ($frame:ident, $kind:ident, $value:expr $(, $extra:expr)?) => { $frame.$kind($value $(, $extra)?) };
}

use {bridge, bridge_argument, bridge_type};

#[link(wasm_import_module = "./zr_vm_browser.js")]
extern "C" {
    fn vm_connected() -> u32;
    fn vm_write_file(path: *const u8, path_length: usize, bytes: *const u8, length: usize) -> u32;
}

/// Whether the page has connected a VM module. No other function may run before that.
pub fn ZrVmBrowser_IsConnected() -> bool {
    unsafe { vm_connected() != 0 }
}

/// Writes a file into the VM's in-memory file system and creates its parent directories.
pub fn ZrVmBrowser_WriteFile(path: &str, bytes: &[u8]) -> ZrRustBindingStatus {
    let written = unsafe { vm_write_file(path.as_ptr(), path.len(), bytes.as_ptr(), bytes.len()) };
    if written != 0 {
        ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_OK
    } else {
        ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_IO_ERROR
    }
}
