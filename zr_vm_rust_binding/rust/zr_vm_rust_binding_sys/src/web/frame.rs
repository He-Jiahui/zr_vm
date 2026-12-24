use std::ffi::{c_char, CStr};
use std::mem::size_of;
use std::sync::atomic::{AtomicU32, Ordering::Relaxed};

use super::callbacks::Thunk;
use crate::*;

#[link(wasm_import_module = "./zr_vm_browser.js")]
extern "C" {
    fn vm_malloc(size: usize) -> u32;
    fn vm_free(pointer: u32);
    fn vm_write(vm: u32, rust: *const u8, length: usize);
    fn vm_read(rust: *mut u8, vm: u32, length: usize);
    fn vm_text_length(vm: u32, limit: usize) -> usize;
}

/// Holds the arguments of nested calls: a host function called by the VM calls it again.
const STACK_BYTES: u32 = 64 * 1024;
static STACK: AtomicU32 = AtomicU32::new(0);
static USED: AtomicU32 = AtomicU32::new(0);

pub(super) unsafe fn write<T>(vm: u32, value: &T) {
    vm_write(vm, (value as *const T).cast(), size_of::<T>());
}

pub(super) unsafe fn read(vm: u32, length: usize) -> Vec<u8> {
    // One more zero byte, because the C API also ends its strings that way.
    let mut bytes = vec![0; length + 1];
    vm_read(bytes.as_mut_ptr(), vm, length);
    bytes
}

struct CopyBack {
    rust: *mut u8,
    vm: u32,
    length: usize,
    text: bool,
}

/// The copies that belong to one call. They are released when the call ends.
pub(super) struct Frame {
    start: u32,
    spilled: Vec<u32>,
    copies: [Option<CopyBack>; 4],
    thunks: Vec<*mut Thunk>,
}

impl Frame {
    pub(super) fn new() -> Self {
        Self {
            start: USED.load(Relaxed),
            spilled: Vec::new(),
            copies: [const { None }; 4],
            thunks: Vec::new(),
        }
    }

    unsafe fn allocate(&mut self, length: usize) -> u32 {
        let size = u32::try_from(length)
            .unwrap_or(u32::MAX)
            .max(1)
            .checked_next_multiple_of(8);
        let used = USED.load(Relaxed);
        if let Some(size) = size.filter(|size| *size <= STACK_BYTES - used) {
            if STACK.load(Relaxed) == 0 {
                STACK.store(Self::malloc(STACK_BYTES as usize), Relaxed);
            }
            USED.store(used + size, Relaxed);
            return STACK.load(Relaxed) + used;
        }
        let pointer = Self::malloc(length);
        self.spilled.push(pointer);
        pointer
    }

    unsafe fn malloc(length: usize) -> u32 {
        let pointer = vm_malloc(length);
        assert!(pointer != 0, "the VM module is out of memory");
        pointer
    }

    fn copy_back(&mut self, rust: *mut u8, vm: u32, length: usize, text: bool) {
        let slot = self.copies.iter_mut().find(|slot| slot.is_none());
        *slot.expect("a call returns at most four values") = Some(CopyBack {
            rust,
            vm,
            length,
            text,
        });
    }

    /// Copies an array and returns its address in the VM. An empty array needs no address.
    pub(super) unsafe fn slice<T>(&mut self, items: *const T, count: usize) -> u32 {
        if items.is_null() || count == 0 {
            return 0;
        }
        let length = count * size_of::<T>();
        let vm = self.allocate(length);
        vm_write(vm, items.cast(), length);
        vm
    }

    /// A structure without pointers into Rust memory.
    pub(super) unsafe fn input<T>(&mut self, value: *const T) -> u32 {
        self.slice(value, 1)
    }

    /// A value the call may read and replace.
    pub(super) unsafe fn inout<T>(&mut self, value: *mut T) -> u32 {
        let vm = self.input(value.cast_const());
        if vm != 0 {
            self.copy_back(value.cast(), vm, size_of::<T>(), false);
        }
        vm
    }

    /// A buffer the call fills with a zero-terminated string.
    pub(super) unsafe fn text_buffer(&mut self, buffer: *mut c_char, length: usize) -> u32 {
        if buffer.is_null() || length == 0 {
            return 0;
        }
        let vm = self.allocate(length);
        write(vm, &0_u8);
        self.copy_back(buffer.cast(), vm, length, true);
        vm
    }

    pub(super) unsafe fn text(&mut self, value: *const c_char) -> u32 {
        if value.is_null() {
            return 0;
        }
        let bytes = CStr::from_ptr(value).to_bytes_with_nul();
        self.slice(bytes.as_ptr(), bytes.len())
    }

    /// Handles are VM pointers already; only their array moves. An empty array keeps an
    /// address, because the C API treats a null one as a mistake.
    pub(super) unsafe fn handles(
        &mut self,
        values: *const *mut ZrRustBindingValue,
        count: usize,
    ) -> u32 {
        if values.is_null() {
            0
        } else if count == 0 {
            self.input(&0_u32)
        } else {
            self.slice(values, count)
        }
    }

    /// Replaces a string pointer inside a structure that is about to be copied.
    pub(super) unsafe fn move_text(&mut self, field: &mut *const c_char) {
        *field = self.text(*field) as *const c_char;
    }

    pub(super) unsafe fn move_texts(&mut self, field: &mut *const *const c_char, count: usize) {
        *field = self.move_items(*field, count, |frame, text| frame.move_text(text));
    }

    /// Copies an array of structures after `convert` has moved what each one points at.
    pub(super) unsafe fn move_items<T: Copy>(
        &mut self,
        items: *const T,
        count: usize,
        mut convert: impl FnMut(&mut Self, &mut T),
    ) -> *const T {
        if items.is_null() || count == 0 {
            return std::ptr::null();
        }
        let mut moved = std::slice::from_raw_parts(items, count).to_vec();
        for item in &mut moved {
            convert(self, item);
        }
        self.slice(moved.as_ptr(), count) as *const T
    }

    /// The VM keeps these callbacks if the call succeeds.
    pub(super) fn adopt(&mut self, thunk: *mut Thunk) {
        self.thunks.push(thunk);
    }

    pub(super) unsafe fn finish(mut self, succeeded: bool) {
        for copy in self.copies.iter_mut().filter_map(Option::take) {
            let length = if copy.text {
                (vm_text_length(copy.vm, copy.length) + 1).min(copy.length)
            } else {
                copy.length
            };
            vm_read(copy.rust, copy.vm, length);
        }
        for thunk in self.thunks.drain(..) {
            Thunk::settle(thunk, succeeded);
        }
    }
}

impl Drop for Frame {
    fn drop(&mut self) {
        USED.store(self.start, Relaxed);
        for pointer in self.spilled.drain(..) {
            unsafe { vm_free(pointer) };
        }
    }
}

/// Whether the VM took ownership of the callbacks passed to a call.
pub(super) trait Outcome {
    fn succeeded(&self) -> bool {
        true
    }
}

impl Outcome for ZrRustBindingStatus {
    fn succeeded(&self) -> bool {
        *self == ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_OK
    }
}

impl Outcome for () {}
impl Outcome for u8 {}
impl Outcome for u64 {}
impl Outcome for ZrRustBindingValueKind {}
impl Outcome for ZrRustBindingOwnershipKind {}
impl Outcome for *mut ZrRustBindingCancellationToken {}
