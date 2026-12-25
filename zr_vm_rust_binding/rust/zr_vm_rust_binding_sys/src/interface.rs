use std::ffi::c_char;

use crate::{TZrSize, ZrRustBindingNativeModule, ZrRustBindingStatus};

#[repr(C)]
pub struct ZrRustBindingInterfacePublisher {
    _private: [u8; 0],
}

// A browser cannot listen on a socket, so the web build has no such symbols.
#[cfg(not(all(target_arch = "wasm32", target_os = "unknown")))]
extern "C" {
    pub fn ZrRustBinding_NativeInterface_Describe(
        modules: *const *const ZrRustBindingNativeModule,
        moduleCount: TZrSize,
        outText: *mut *mut c_char,
    ) -> ZrRustBindingStatus;
    pub fn ZrRustBinding_NativeInterface_FreeText(text: *mut c_char);
    pub fn ZrRustBinding_InterfacePublisher_Start(
        directory: *const c_char,
        text: *const c_char,
        outPublisher: *mut *mut ZrRustBindingInterfacePublisher,
    ) -> ZrRustBindingStatus;
    pub fn ZrRustBinding_InterfacePublisher_Update(
        publisher: *mut ZrRustBindingInterfacePublisher,
        text: *const c_char,
    ) -> ZrRustBindingStatus;
    pub fn ZrRustBinding_InterfacePublisher_GetEndpoint(
        publisher: *const ZrRustBindingInterfacePublisher,
        buffer: *mut c_char,
        bufferSize: TZrSize,
    ) -> ZrRustBindingStatus;
    pub fn ZrRustBinding_InterfacePublisher_Stop(publisher: *mut ZrRustBindingInterfacePublisher);
}
