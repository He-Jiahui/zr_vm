/// 不透明 native 快照句柄；释放与回滚均通过同一 VM owner 的 C ABI 完成。
#[repr(C)]
pub struct ZrRustBindingProjectSessionCheckpoint {
    _private: [u8; 0],
}

#[cfg(not(all(target_arch = "wasm32", target_os = "unknown")))]
extern "C" {
    pub fn ZrRustBinding_ProjectSession_Checkpoint(
        session: *mut super::ZrRustBindingProjectSession,
        out_checkpoint: *mut *mut ZrRustBindingProjectSessionCheckpoint,
    ) -> super::ZrRustBindingStatus;
    pub fn ZrRustBinding_ProjectSession_Rollback(
        session: *mut super::ZrRustBindingProjectSession,
        checkpoint: *const ZrRustBindingProjectSessionCheckpoint,
    ) -> super::ZrRustBindingStatus;
    pub fn ZrRustBinding_ProjectSessionCheckpoint_Free(
        checkpoint: *mut ZrRustBindingProjectSessionCheckpoint,
    ) -> super::ZrRustBindingStatus;
}
