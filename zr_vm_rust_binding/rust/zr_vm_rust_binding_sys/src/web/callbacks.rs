//! Rust callbacks the VM can call. The VM's function table holds one JavaScript function per
//! callback type; it receives a pointer to the Rust callback as its user data.

use std::ffi::c_void;
use std::mem::transmute;
use std::ptr;

use super::frame::{self, Frame};
use crate::*;

#[link(wasm_import_module = "./zr_vm_browser.js")]
extern "C" {
    fn vm_callback(kind: u32) -> u32;
}

// The order of the functions that `connect` puts in the VM's table.
pub(super) const CALL: u32 = 0;
const DESTROY: u32 = 1;
pub(super) const VISIT_ARGUMENT: u32 = 2;
pub(super) const VISIT_STRING: u32 = 3;

pub(super) unsafe fn vm_function(kind: u32) -> u32 {
    vm_callback(kind)
}

/// A registered host function. The VM owns it once registration succeeds.
pub(super) struct Thunk {
    callback: FZrRustBindingNativeCallback,
    user_data: TZrPtr,
    destroy: FZrRustBindingDestroyCallback,
    owned_by_vm: bool,
}

impl Thunk {
    /// Points the callback fields of a descriptor at the VM's functions.
    pub(super) unsafe fn install(
        frame: &mut Frame,
        callback: &mut FZrRustBindingNativeCallback,
        user_data: &mut TZrPtr,
        destroy: &mut FZrRustBindingDestroyCallback,
    ) {
        if callback.is_none() && destroy.is_none() {
            return;
        }
        let thunk = Box::into_raw(Box::new(Thunk {
            callback: *callback,
            user_data: *user_data,
            destroy: *destroy,
            owned_by_vm: false,
        }));
        frame.adopt(thunk);
        *user_data = thunk.cast();
        // Table indices of the other module, which this one only stores.
        if callback.is_some() {
            *callback = transmute::<u32, FZrRustBindingNativeCallback>(vm_function(CALL));
        }
        *destroy = transmute::<u32, FZrRustBindingDestroyCallback>(vm_function(DESTROY));
    }

    /// After a failed registration the caller still owns the user data.
    pub(super) unsafe fn settle(thunk: *mut Thunk, registered: bool) {
        if registered {
            (*thunk).owned_by_vm = true;
        } else {
            drop(Box::from_raw(thunk));
        }
    }
}

/// The visitor of a synchronous call; it stays on the caller's stack.
pub(super) struct Visit<F> {
    pub(super) visitor: F,
    pub(super) user_data: TZrPtr,
}

/// Called by `web/zr_vm_browser.js`.
///
/// # Safety
/// `thunk` comes from `Thunk::install`, and `out_result` is an address in the VM.
#[no_mangle]
pub unsafe extern "C" fn zr_vm_browser_call(
    context: *mut ZrRustBindingNativeCallContext,
    thunk: *const c_void,
    out_result: u32,
) -> ZrRustBindingStatus {
    let thunk = &*thunk.cast::<Thunk>();
    let Some(callback) = thunk.callback else {
        return ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT;
    };
    let mut result = ptr::null_mut();
    let status = callback(context, thunk.user_data, &mut result);
    frame::write(out_result, &result);
    status
}

/// Called by `web/zr_vm_browser.js`.
///
/// # Safety
/// `thunk` comes from `Thunk::install` and isn't used again.
#[no_mangle]
pub unsafe extern "C" fn zr_vm_browser_destroy(thunk: *mut c_void) {
    let thunk = thunk.cast::<Thunk>();
    // A registration that fails halfway destroys what it copied, but the caller still owns
    // the user data and `settle` frees the rest.
    if !(*thunk).owned_by_vm {
        return;
    }
    let thunk = Box::from_raw(thunk);
    if let Some(destroy) = thunk.destroy {
        destroy(thunk.user_data);
    }
}

/// Called by `web/zr_vm_browser.js`.
///
/// # Safety
/// `visit` belongs to the `WithArgument` call that is running.
#[no_mangle]
pub unsafe extern "C" fn zr_vm_browser_visit_argument(
    argument: *const ZrRustBindingNativeArgumentView,
    visit: *const c_void,
) -> ZrRustBindingStatus {
    let visit = &*visit.cast::<Visit<FZrRustBindingNativeArgumentVisitor>>();
    match visit.visitor {
        Some(visitor) => visitor(argument, visit.user_data),
        None => ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
    }
}

/// Called by `web/zr_vm_browser.js`.
///
/// # Safety
/// `visit` belongs to the `WithString` call that is running, and `utf8` is a VM address.
#[no_mangle]
pub unsafe extern "C" fn zr_vm_browser_visit_string(
    utf8: u32,
    length: usize,
    visit: *const c_void,
) -> ZrRustBindingStatus {
    let visit = &*visit.cast::<Visit<FZrRustBindingNativeStringVisitor>>();
    let text = frame::read(utf8, length);
    match visit.visitor {
        Some(visitor) => visitor(text.as_ptr().cast(), length, visit.user_data),
        None => ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
    }
}
