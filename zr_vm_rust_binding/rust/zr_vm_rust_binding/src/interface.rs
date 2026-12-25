use std::ffi::CStr;
use std::path::Path;
use std::ptr::{self, NonNull};

use crate::{
    check_status, path_to_cstring, read_string_with, string_to_cstring, sys, Error, NativeModule,
};

/// Where the language server looks for a published description, below the project directory.
pub const INTERFACE_DIRECTORY: &str = ".zircon/zr-language";

/// Describes built native modules as JSON for tools such as the language server.
/// The modules need not be registered on a runtime.
pub fn describe_native_modules<'a>(
    modules: impl IntoIterator<Item = &'a NativeModule>,
) -> Result<String, Error> {
    let modules: Vec<_> = modules
        .into_iter()
        .map(|module| module.raw.cast_const())
        .collect();
    let mut text = ptr::null_mut();
    check_status(unsafe {
        sys::ZrRustBinding_NativeInterface_Describe(modules.as_ptr(), modules.len(), &mut text)
    })?;
    let description = unsafe { CStr::from_ptr(text) }
        .to_string_lossy()
        .into_owned();
    unsafe { sys::ZrRustBinding_NativeInterface_FreeText(text) };
    Ok(description)
}

/// Serves a description on a loopback port and keeps a copy on disk for offline use.
/// Dropping it stops the service; the saved description stays.
#[derive(Debug)]
pub struct InterfacePublisher(NonNull<sys::ZrRustBindingInterfacePublisher>);

// The C publisher locks its text and shares no state with a runtime.
unsafe impl Send for InterfacePublisher {}
unsafe impl Sync for InterfacePublisher {}

impl InterfacePublisher {
    /// `directory` is `<project>/` followed by [`INTERFACE_DIRECTORY`] for the language server.
    pub fn start(directory: impl AsRef<Path>, description: &str) -> Result<Self, Error> {
        let directory = path_to_cstring(directory.as_ref())?;
        let description = string_to_cstring(description)?;
        let mut raw = ptr::null_mut();
        check_status(unsafe {
            sys::ZrRustBinding_InterfacePublisher_Start(
                directory.as_ptr(),
                description.as_ptr(),
                &mut raw,
            )
        })?;
        Ok(Self(
            NonNull::new(raw).expect("a started publisher is never null"),
        ))
    }

    /// The socket serves the new description at once. The saved copy follows shortly after.
    pub fn update(&self, description: &str) -> Result<(), Error> {
        let description = string_to_cstring(description)?;
        check_status(unsafe {
            sys::ZrRustBinding_InterfacePublisher_Update(self.0.as_ptr(), description.as_ptr())
        })
    }

    /// The published `127.0.0.1:<port>` address.
    pub fn endpoint(&self) -> Result<String, Error> {
        read_string_with(|buffer, length| unsafe {
            sys::ZrRustBinding_InterfacePublisher_GetEndpoint(self.0.as_ptr(), buffer, length)
        })
    }
}

impl Drop for InterfacePublisher {
    fn drop(&mut self) {
        unsafe { sys::ZrRustBinding_InterfacePublisher_Stop(self.0.as_ptr()) };
    }
}
