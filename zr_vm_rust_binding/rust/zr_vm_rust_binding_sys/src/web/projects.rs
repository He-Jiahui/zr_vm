use super::{bridge, frame::Frame};
use crate::*;
use std::ffi::c_char;

bridge! {
    ZrRustBinding_GetLastErrorInfo(outErrorInfo: *mut ZrRustBindingErrorInfo as inout);
    ZrRustBinding_Runtime_NewBare(
        options: *const ZrRustBindingRuntimeOptions as input,
        outRuntime: *mut *mut ZrRustBindingRuntime as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Runtime_NewStandard(
        options: *const ZrRustBindingRuntimeOptions as input,
        outRuntime: *mut *mut ZrRustBindingRuntime as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Runtime_Free(runtime: *mut ZrRustBindingRuntime as raw) -> ZrRustBindingStatus;
    ZrRustBinding_Project_Scaffold(
        options: *const ZrRustBindingScaffoldOptions as scaffold_options,
        outWorkspace: *mut *mut ZrRustBindingProjectWorkspace as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Project_Open(
        projectPath: *const c_char as text,
        outWorkspace: *mut *mut ZrRustBindingProjectWorkspace as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ProjectWorkspace_Free(
        workspace: *mut ZrRustBindingProjectWorkspace as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ProjectWorkspace_GetProjectPath(
        workspace: *const ZrRustBindingProjectWorkspace as raw,
        buffer: *mut c_char as text_buffer [bufferSize],
        bufferSize: TZrSize as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ProjectWorkspace_GetProjectRoot(
        workspace: *const ZrRustBindingProjectWorkspace as raw,
        buffer: *mut c_char as text_buffer [bufferSize],
        bufferSize: TZrSize as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ProjectWorkspace_GetManifestPath(
        workspace: *const ZrRustBindingProjectWorkspace as raw,
        buffer: *mut c_char as text_buffer [bufferSize],
        bufferSize: TZrSize as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ProjectWorkspace_GetEntryModule(
        workspace: *const ZrRustBindingProjectWorkspace as raw,
        buffer: *mut c_char as text_buffer [bufferSize],
        bufferSize: TZrSize as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ProjectWorkspace_ResolveArtifacts(
        workspace: *const ZrRustBindingProjectWorkspace as raw,
        moduleName: *const c_char as text,
        zroBuffer: *mut c_char as text_buffer [zroBufferSize],
        zroBufferSize: TZrSize as raw,
        zriBuffer: *mut c_char as text_buffer [zriBufferSize],
        zriBufferSize: TZrSize as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ProjectWorkspace_LoadManifest(
        workspace: *const ZrRustBindingProjectWorkspace as raw,
        outManifestSnapshot: *mut *mut ZrRustBindingManifestSnapshot as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ManifestSnapshot_GetVersion(
        manifestSnapshot: *const ZrRustBindingManifestSnapshot as raw,
        outVersion: *mut TZrUInt32 as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ManifestSnapshot_GetEntryCount(
        manifestSnapshot: *const ZrRustBindingManifestSnapshot as raw,
        outEntryCount: *mut TZrSize as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ManifestSnapshot_FindEntry(
        manifestSnapshot: *const ZrRustBindingManifestSnapshot as raw,
        moduleName: *const c_char as text,
        outEntryIndex: *mut TZrSize as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ManifestSnapshot_GetEntryModuleName(
        manifestSnapshot: *const ZrRustBindingManifestSnapshot as raw,
        entryIndex: TZrSize as raw,
        buffer: *mut c_char as text_buffer [bufferSize],
        bufferSize: TZrSize as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ManifestSnapshot_GetEntrySourceHash(
        manifestSnapshot: *const ZrRustBindingManifestSnapshot as raw,
        entryIndex: TZrSize as raw,
        buffer: *mut c_char as text_buffer [bufferSize],
        bufferSize: TZrSize as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ManifestSnapshot_GetEntryZroHash(
        manifestSnapshot: *const ZrRustBindingManifestSnapshot as raw,
        entryIndex: TZrSize as raw,
        buffer: *mut c_char as text_buffer [bufferSize],
        bufferSize: TZrSize as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ManifestSnapshot_GetEntryZroPath(
        manifestSnapshot: *const ZrRustBindingManifestSnapshot as raw,
        entryIndex: TZrSize as raw,
        buffer: *mut c_char as text_buffer [bufferSize],
        bufferSize: TZrSize as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ManifestSnapshot_GetEntryZriPath(
        manifestSnapshot: *const ZrRustBindingManifestSnapshot as raw,
        entryIndex: TZrSize as raw,
        buffer: *mut c_char as text_buffer [bufferSize],
        bufferSize: TZrSize as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ManifestSnapshot_GetEntryImportCount(
        manifestSnapshot: *const ZrRustBindingManifestSnapshot as raw,
        entryIndex: TZrSize as raw,
        outImportCount: *mut TZrSize as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ManifestSnapshot_GetEntryImport(
        manifestSnapshot: *const ZrRustBindingManifestSnapshot as raw,
        entryIndex: TZrSize as raw,
        importIndex: TZrSize as raw,
        buffer: *mut c_char as text_buffer [bufferSize],
        bufferSize: TZrSize as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ManifestSnapshot_Free(
        manifestSnapshot: *mut ZrRustBindingManifestSnapshot as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Project_Compile(
        runtime: *mut ZrRustBindingRuntime as raw,
        workspace: *const ZrRustBindingProjectWorkspace as raw,
        options: *const ZrRustBindingCompileOptions as input,
        outCompileResult: *mut *mut ZrRustBindingCompileResult as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_CompileResult_GetCounts(
        compileResult: *const ZrRustBindingCompileResult as raw,
        outCompiledCount: *mut TZrSize as inout,
        outSkippedCount: *mut TZrSize as inout,
        outRemovedCount: *mut TZrSize as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_CompileResult_Free(
        compileResult: *mut ZrRustBindingCompileResult as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Project_Run(
        runtime: *mut ZrRustBindingRuntime as raw,
        workspace: *const ZrRustBindingProjectWorkspace as raw,
        options: *const ZrRustBindingRunOptions as run_options,
        outResult: *mut *mut ZrRustBindingValue as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Project_CallModuleExport(
        runtime: *mut ZrRustBindingRuntime as raw,
        workspace: *const ZrRustBindingProjectWorkspace as raw,
        options: *const ZrRustBindingRunOptions as run_options,
        moduleName: *const c_char as text,
        exportName: *const c_char as text,
        arguments: *const *mut ZrRustBindingValue as handles [argumentCount],
        argumentCount: TZrSize as raw,
        outResult: *mut *mut ZrRustBindingValue as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ProjectSession_Start(
        runtime: *mut ZrRustBindingRuntime as raw,
        workspace: *const ZrRustBindingProjectWorkspace as raw,
        options: *const ZrRustBindingRunOptions as run_options,
        outSession: *mut *mut ZrRustBindingProjectSession as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ProjectSession_CallModuleExport(
        session: *mut ZrRustBindingProjectSession as raw,
        moduleName: *const c_char as text,
        exportName: *const c_char as text,
        arguments: *const *mut ZrRustBindingValue as handles [argumentCount],
        argumentCount: TZrSize as raw,
        outResult: *mut *mut ZrRustBindingValue as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ProjectSession_GcStep(
        session: *mut ZrRustBindingProjectSession as raw,
        maxPauseMicros: TZrUInt64 as raw,
        outResult: *mut ZrRustBindingGcStepResult as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ProjectSession_Free(
        session: *mut ZrRustBindingProjectSession as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ExecutionNowMicros() -> TZrUInt64;
    ZrRustBinding_CancellationToken_New() -> *mut ZrRustBindingCancellationToken;
    ZrRustBinding_CancellationToken_Cancel(token: *mut ZrRustBindingCancellationToken as raw);
    ZrRustBinding_CancellationToken_IsCancelled(
        token: *const ZrRustBindingCancellationToken as raw,
    ) -> TZrBool;
    ZrRustBinding_CancellationToken_Free(token: *mut ZrRustBindingCancellationToken as raw);
    ZrRustBinding_ProjectSession_CallModuleExportWithBudget(
        session: *mut ZrRustBindingProjectSession as raw,
        moduleName: *const c_char as text,
        exportName: *const c_char as text,
        arguments: *const *mut ZrRustBindingValue as handles [argumentCount],
        argumentCount: TZrSize as raw,
        budget: *const ZrRustBindingCallBudget as input,
        outUsage: *mut ZrRustBindingCallUsage as inout,
        outResult: *mut *mut ZrRustBindingValue as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ProjectSession_Checkpoint(
        session: *mut ZrRustBindingProjectSession as raw,
        out_checkpoint: *mut *mut ZrRustBindingProjectSessionCheckpoint as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ProjectSession_Rollback(
        session: *mut ZrRustBindingProjectSession as raw,
        checkpoint: *const ZrRustBindingProjectSessionCheckpoint as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_ProjectSessionCheckpoint_Free(
        checkpoint: *mut ZrRustBindingProjectSessionCheckpoint as raw,
    ) -> ZrRustBindingStatus;
}

impl Frame {
    unsafe fn scaffold_options(&mut self, options: *const ZrRustBindingScaffoldOptions) -> u32 {
        self.move_items(options, 1, |frame, options| {
            frame.move_text(&mut options.rootPath);
            frame.move_text(&mut options.projectName);
        }) as u32
    }

    unsafe fn run_options(&mut self, options: *const ZrRustBindingRunOptions) -> u32 {
        self.move_items(options, 1, |frame, options| {
            frame.move_text(&mut options.moduleName);
            frame.move_texts(&mut options.programArgs, options.programArgCount);
        }) as u32
    }
}

unsafe fn default_allocator(
    options: *const ZrRustBindingRuntimeOptionsEx,
) -> Result<*const ZrRustBindingRuntimeOptions, ZrRustBindingStatus> {
    match options.as_ref() {
        None => Err(ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT),
        Some(options) if options.allocator.is_some() => {
            Err(ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_UNSUPPORTED)
        }
        Some(options) => Ok(&options.runtime),
    }
}

/// The VM's heap is its own memory, so a Rust allocator can't serve it and is unsupported.
///
/// # Safety
/// The same rules as the C function of this name.
pub unsafe fn ZrRustBinding_Runtime_NewBareEx(
    options: *const ZrRustBindingRuntimeOptionsEx,
    outRuntime: *mut *mut ZrRustBindingRuntime,
) -> ZrRustBindingStatus {
    match default_allocator(options) {
        Ok(options) => ZrRustBinding_Runtime_NewBare(options, outRuntime),
        Err(status) => status,
    }
}

/// See [`ZrRustBinding_Runtime_NewBareEx`].
///
/// # Safety
/// The same rules as the C function of this name.
pub unsafe fn ZrRustBinding_Runtime_NewStandardEx(
    options: *const ZrRustBindingRuntimeOptionsEx,
    outRuntime: *mut *mut ZrRustBindingRuntime,
) -> ZrRustBindingStatus {
    match default_allocator(options) {
        Ok(options) => ZrRustBinding_Runtime_NewStandard(options, outRuntime),
        Err(status) => status,
    }
}
