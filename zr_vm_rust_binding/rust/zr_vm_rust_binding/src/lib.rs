use std::ffi::{CStr, CString};
use std::fmt;
use std::os::raw::c_char;
use std::path::{Path, PathBuf};
use std::ptr;

use zr_vm_rust_binding_sys as sys;

#[cfg(all(target_arch = "wasm32", target_os = "unknown"))]
pub mod browser;
mod execution_budget;
mod gc;
#[cfg(not(all(target_arch = "wasm32", target_os = "unknown")))]
mod interface;
mod native;
mod native_argument_view;
mod project_session_checkpoint;
pub use execution_budget::*;
pub use gc::GcStepResult;
#[cfg(not(all(target_arch = "wasm32", target_os = "unknown")))]
pub use interface::*;
pub use native::*;
pub use native_argument_view::*;
pub use project_session_checkpoint::*;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ExecutionMode {
    Interp,
    Binary,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ValueKind {
    Null,
    Bool,
    Int,
    Float,
    String,
    Array,
    Object,
    Function,
    NativePointer,
    Unknown,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum OwnershipKind {
    None,
    Unique,
    Shared,
    Weak,
    Borrowed,
    Loaned,
}

#[derive(Debug, Clone)]
pub struct Error {
    pub status: sys::ZrRustBindingStatus,
    pub message: String,
}

impl Error {
    pub fn new(status: sys::ZrRustBindingStatus, message: impl Into<String>) -> Self {
        Self {
            status,
            message: message.into(),
        }
    }
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{:?}: {}", self.status, self.message)
    }
}

impl std::error::Error for Error {}

#[derive(Clone, Copy, Debug, Default)]
pub struct RuntimeOptions {
    pub heap_limit_bytes: u64,
    pub pause_budget_us: u64,
    pub remark_budget_us: u64,
    pub worker_count: u32,
}

#[derive(Clone, Debug, Default)]
pub struct CompileOptions {
    pub emit_intermediate: bool,
    pub incremental: bool,
}

#[derive(Clone, Debug)]
pub struct RunOptions {
    pub execution_mode: ExecutionMode,
    pub module_name: Option<String>,
    pub program_args: Vec<String>,
}

impl Default for RunOptions {
    fn default() -> Self {
        Self {
            execution_mode: ExecutionMode::Interp,
            module_name: None,
            program_args: Vec::new(),
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CompileResult {
    pub compiled: usize,
    pub skipped: usize,
    pub removed: usize,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ArtifactPaths {
    pub zro: PathBuf,
    pub zri: PathBuf,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ManifestEntry {
    pub module_name: String,
    pub source_hash: String,
    pub zro_hash: String,
    pub zro_path: PathBuf,
    pub zri_path: PathBuf,
    pub imports: Vec<String>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Manifest {
    pub version: u32,
    pub entries: Vec<ManifestEntry>,
}

// FFI 错误只返回状态码；安全层紧接失败调用复制 C 侧快照，再以直接状态码作为权威结果。
fn last_error() -> Error {
    let mut error = sys::ZrRustBindingErrorInfo {
        status: sys::ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_INTERNAL_ERROR,
        message: [0; 512],
    };
    unsafe { sys::ZrRustBinding_GetLastErrorInfo(&mut error) };
    let message = unsafe { CStr::from_ptr(error.message.as_ptr()) }
        .to_string_lossy()
        .into_owned();
    Error {
        status: error.status,
        message,
    }
}

fn check_status(status: sys::ZrRustBindingStatus) -> Result<(), Error> {
    if status == sys::ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_OK {
        Ok(())
    } else {
        let mut error = last_error();
        // 直接返回码才是权威值；C 错误快照目前是进程共享状态，并发调用还可能覆盖文案。
        error.status = status;
        if error.message.is_empty() {
            error.message = format!("{status:?}");
        }
        Err(error)
    }
}

// BUG: Unix Path 可包含非 UTF-8 字节；to_string_lossy 会替换它们，使 C 侧访问另一个路径。
// 下一步应以 Unix OsStr 原始字节与 Windows 原生路径约定分别核验，不能把 NUL 检查当作完整编码验证。
fn path_to_cstring(path: &Path) -> Result<CString, Error> {
    CString::new(path.to_string_lossy().as_bytes()).map_err(|_| Error {
        status: sys::ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
        message: format!("path contains interior NUL: {}", path.display()),
    })
}

fn string_to_cstring(value: &str) -> Result<CString, Error> {
    CString::new(value).map_err(|_| Error {
        status: sys::ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
        message: "string contains interior NUL".to_string(),
    })
}

// C ABI 采用调用方缓冲区；当前固定 4096 字节，过长文本会返回 BUFFER_TOO_SMALL。
fn read_string_with<F>(mut call: F) -> Result<String, Error>
where
    F: FnMut(*mut c_char, usize) -> sys::ZrRustBindingStatus,
{
    let mut buffer = vec![0 as c_char; 4096];
    check_status(call(buffer.as_mut_ptr(), buffer.len()))?;
    Ok(unsafe { CStr::from_ptr(buffer.as_ptr()) }
        .to_string_lossy()
        .into_owned())
}

fn to_sys_runtime_options(options: RuntimeOptions) -> sys::ZrRustBindingRuntimeOptions {
    sys::ZrRustBindingRuntimeOptions {
        heapLimitBytes: options.heap_limit_bytes,
        pauseBudgetUs: options.pause_budget_us,
        remarkBudgetUs: options.remark_budget_us,
        workerCount: options.worker_count,
    }
}

// C 调用仅借用这些 CString 和指针数组；把它们保存在同一对象中直到同步 FFI 返回。
struct RunOptionsOwned {
    sys_options: sys::ZrRustBindingRunOptions,
    _args: Vec<CString>,
    _arg_ptrs: Vec<*const c_char>,
    _module_name: Option<CString>,
}

fn to_sys_run_options(options: &RunOptions) -> Result<RunOptionsOwned, Error> {
    let module_name = match &options.module_name {
        Some(name) => Some(string_to_cstring(name)?),
        None => None,
    };
    let args = options
        .program_args
        .iter()
        .map(|arg| string_to_cstring(arg))
        .collect::<Result<Vec<_>, _>>()?;
    let arg_ptrs = args.iter().map(|arg| arg.as_ptr()).collect::<Vec<_>>();
    let sys_options = sys::ZrRustBindingRunOptions {
        executionMode: match options.execution_mode {
            ExecutionMode::Interp => {
                sys::ZrRustBindingExecutionMode::ZR_RUST_BINDING_EXECUTION_MODE_INTERP
            }
            ExecutionMode::Binary => {
                sys::ZrRustBindingExecutionMode::ZR_RUST_BINDING_EXECUTION_MODE_BINARY
            }
        },
        moduleName: module_name
            .as_ref()
            .map_or(ptr::null(), |value| value.as_ptr()),
        programArgs: if arg_ptrs.is_empty() {
            ptr::null()
        } else {
            arg_ptrs.as_ptr()
        },
        programArgCount: arg_ptrs.len(),
    };
    Ok(RunOptionsOwned {
        sys_options,
        _args: args,
        _arg_ptrs: arg_ptrs,
        _module_name: module_name,
    })
}

fn module_export_argument_ptrs<'a>(
    arg_ptrs: &'a [*mut sys::ZrRustBindingValue],
    empty_arg_ptrs: &'a [*mut sys::ZrRustBindingValue; 1],
) -> *const *mut sys::ZrRustBindingValue {
    // The native export call validates the argument pointer before observing
    // the zero argument count, so empty Rust slices still need a valid base.
    if arg_ptrs.is_empty() {
        empty_arg_ptrs.as_ptr()
    } else {
        arg_ptrs.as_ptr()
    }
}

/// 选择 bare 或 standard provider 并传入 GC 参数；当前只有 standard 支持项目执行。
pub struct RuntimeBuilder {
    options: RuntimeOptions,
    standard: bool,
    allocator: Option<(sys::HostAllocator, sys::TZrPtr)>,
}

impl RuntimeBuilder {
    pub fn bare() -> Self {
        Self {
            options: RuntimeOptions::default(),
            standard: false,
            allocator: None,
        }
    }

    pub fn standard() -> Self {
        Self {
            options: RuntimeOptions::default(),
            standard: true,
            allocator: None,
        }
    }

    pub fn options(mut self, options: RuntimeOptions) -> Self {
        self.options = options;
        self
    }

    /// Route managed VM heap allocations through a host callback.
    ///
    /// # Safety
    /// The callback must be thread-safe, never unwind, and implement realloc semantics.
    /// Its code and context must outlive every dependent session and value, even if
    /// the Runtime is dropped first. A failed resize must preserve the old allocation.
    pub unsafe fn with_allocator(
        mut self,
        callback: sys::HostAllocator,
        context: sys::TZrPtr,
    ) -> Self {
        self.allocator = Some((callback, context));
        self
    }

    pub fn build(self) -> Result<Runtime, Error> {
        let mut raw = ptr::null_mut();
        let options = to_sys_runtime_options(self.options);
        let status = unsafe {
            if let Some((callback, context)) = self.allocator {
                let extended = sys::ZrRustBindingRuntimeOptionsEx {
                    structSize: std::mem::size_of::<sys::ZrRustBindingRuntimeOptionsEx>(),
                    runtime: options,
                    allocator: Some(callback),
                    allocatorContext: context,
                };
                if self.standard {
                    sys::ZrRustBinding_Runtime_NewStandardEx(&extended, &mut raw)
                } else {
                    sys::ZrRustBinding_Runtime_NewBareEx(&extended, &mut raw)
                }
            } else if self.standard {
                sys::ZrRustBinding_Runtime_NewStandard(&options, &mut raw)
            } else {
                sys::ZrRustBinding_Runtime_NewBare(&options, &mut raw)
            }
        };
        check_status(status)?;
        Ok(Runtime { raw })
    }
}

/// 持有 C runtime 的注册表；session 和返回值另持有执行 global，不依赖此 wrapper 存活。
pub struct Runtime {
    raw: *mut sys::ZrRustBindingRuntime,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(u32)]
pub enum JitMode {
    #[default]
    Off,
    Quick,
    Tiered,
}

#[derive(Clone, Copy, Debug)]
pub struct JitOptions {
    pub mode: JitMode,
    pub threshold: u32,
    pub queue_capacity: u32,
    pub workers: u32,
    pub code_budget: u64,
}

impl Default for JitOptions {
    fn default() -> Self {
        Self {
            mode: JitMode::Off,
            threshold: 30,
            queue_capacity: 256,
            workers: 1,
            code_budget: 64 << 20,
        }
    }
}

impl Runtime {
    /// Applies to new project runs and sessions. Existing sessions keep their own provider.
    #[cfg(not(all(target_arch = "wasm32", target_os = "unknown")))]
    pub fn set_jit(&mut self, options: JitOptions) -> Result<(), Error> {
        check_status(unsafe {
            sys::ZrRustBinding_Runtime_SetJit(
                self.raw,
                options.mode as u32,
                options.threshold,
                options.queue_capacity,
                options.workers,
                options.code_budget,
            )
        })
    }
}

impl Drop for Runtime {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe {
                let _ = sys::ZrRustBinding_Runtime_Free(self.raw);
            }
            self.raw = ptr::null_mut();
        }
    }
}

/// 持有 CLI 项目路径与清单上下文；编译读取该上下文，run/start_session 另建立执行 global。
pub struct ProjectWorkspace {
    raw: *mut sys::ZrRustBindingProjectWorkspace,
}

impl ProjectWorkspace {
    pub fn scaffold(root: impl AsRef<Path>, project_name: &str) -> Result<Self, Error> {
        // TODO: 安全层固定 overwriteExisting=1；复用已有目录会覆盖项目文件，应确认是否需暴露拒绝覆盖选项。
        let root = path_to_cstring(root.as_ref())?;
        let project_name = string_to_cstring(project_name)?;
        let options = sys::ZrRustBindingScaffoldOptions {
            rootPath: root.as_ptr(),
            projectName: project_name.as_ptr(),
            overwriteExisting: 1,
        };
        let mut raw = ptr::null_mut();
        check_status(unsafe { sys::ZrRustBinding_Project_Scaffold(&options, &mut raw) })?;
        Ok(Self { raw })
    }

    pub fn open(project_path: impl AsRef<Path>) -> Result<Self, Error> {
        let project_path = path_to_cstring(project_path.as_ref())?;
        let mut raw = ptr::null_mut();
        check_status(unsafe { sys::ZrRustBinding_Project_Open(project_path.as_ptr(), &mut raw) })?;
        Ok(Self { raw })
    }

    pub fn project_path(&self) -> Result<PathBuf, Error> {
        Ok(PathBuf::from(read_string_with(|buffer, len| unsafe {
            sys::ZrRustBinding_ProjectWorkspace_GetProjectPath(self.raw, buffer, len)
        })?))
    }

    pub fn project_root(&self) -> Result<PathBuf, Error> {
        Ok(PathBuf::from(read_string_with(|buffer, len| unsafe {
            sys::ZrRustBinding_ProjectWorkspace_GetProjectRoot(self.raw, buffer, len)
        })?))
    }

    pub fn manifest_path(&self) -> Result<PathBuf, Error> {
        Ok(PathBuf::from(read_string_with(|buffer, len| unsafe {
            sys::ZrRustBinding_ProjectWorkspace_GetManifestPath(self.raw, buffer, len)
        })?))
    }

    pub fn entry_module(&self) -> Result<String, Error> {
        read_string_with(|buffer, len| unsafe {
            sys::ZrRustBinding_ProjectWorkspace_GetEntryModule(self.raw, buffer, len)
        })
    }

    pub fn resolve_artifacts(&self, module_name: Option<&str>) -> Result<ArtifactPaths, Error> {
        let module_name = module_name.map(string_to_cstring).transpose()?;
        let mut zro = vec![0 as c_char; 4096];
        let mut zri = vec![0 as c_char; 4096];
        check_status(unsafe {
            sys::ZrRustBinding_ProjectWorkspace_ResolveArtifacts(
                self.raw,
                module_name
                    .as_ref()
                    .map_or(ptr::null(), |name| name.as_ptr()),
                zro.as_mut_ptr(),
                zro.len(),
                zri.as_mut_ptr(),
                zri.len(),
            )
        })?;
        Ok(ArtifactPaths {
            zro: PathBuf::from(
                unsafe { CStr::from_ptr(zro.as_ptr()) }
                    .to_string_lossy()
                    .into_owned(),
            ),
            zri: PathBuf::from(
                unsafe { CStr::from_ptr(zri.as_ptr()) }
                    .to_string_lossy()
                    .into_owned(),
            ),
        })
    }

    pub fn load_manifest(&self) -> Result<Manifest, Error> {
        // TODO: raw 尚无 RAII 守卫；当前 version/count getter 仅拒绝空指针，正常路径不触发失败，
        // 若 getter 日后增加 I/O 或格式验证，`?` 将绕过 ManifestSnapshot_Free，应先统一失败清理。
        let mut raw = ptr::null_mut();
        check_status(unsafe {
            sys::ZrRustBinding_ProjectWorkspace_LoadManifest(self.raw, &mut raw)
        })?;

        let mut version = 0u32;
        let mut entry_count = 0usize;
        check_status(unsafe { sys::ZrRustBinding_ManifestSnapshot_GetVersion(raw, &mut version) })?;
        check_status(unsafe {
            sys::ZrRustBinding_ManifestSnapshot_GetEntryCount(raw, &mut entry_count)
        })?;

        let manifest_result = (|| {
            let mut entries = Vec::with_capacity(entry_count);
            for entry_index in 0..entry_count {
                let module_name = read_string_with(|buffer, len| unsafe {
                    sys::ZrRustBinding_ManifestSnapshot_GetEntryModuleName(
                        raw,
                        entry_index,
                        buffer,
                        len,
                    )
                })?;
                let source_hash = read_string_with(|buffer, len| unsafe {
                    sys::ZrRustBinding_ManifestSnapshot_GetEntrySourceHash(
                        raw,
                        entry_index,
                        buffer,
                        len,
                    )
                })?;
                let zro_hash = read_string_with(|buffer, len| unsafe {
                    sys::ZrRustBinding_ManifestSnapshot_GetEntryZroHash(
                        raw,
                        entry_index,
                        buffer,
                        len,
                    )
                })?;
                let zro_path = PathBuf::from(read_string_with(|buffer, len| unsafe {
                    sys::ZrRustBinding_ManifestSnapshot_GetEntryZroPath(
                        raw,
                        entry_index,
                        buffer,
                        len,
                    )
                })?);
                let zri_path = PathBuf::from(read_string_with(|buffer, len| unsafe {
                    sys::ZrRustBinding_ManifestSnapshot_GetEntryZriPath(
                        raw,
                        entry_index,
                        buffer,
                        len,
                    )
                })?);
                let mut import_count = 0usize;
                check_status(unsafe {
                    sys::ZrRustBinding_ManifestSnapshot_GetEntryImportCount(
                        raw,
                        entry_index,
                        &mut import_count,
                    )
                })?;
                let mut imports = Vec::with_capacity(import_count);
                for import_index in 0..import_count {
                    imports.push(read_string_with(|buffer, len| unsafe {
                        sys::ZrRustBinding_ManifestSnapshot_GetEntryImport(
                            raw,
                            entry_index,
                            import_index,
                            buffer,
                            len,
                        )
                    })?);
                }

                entries.push(ManifestEntry {
                    module_name,
                    source_hash,
                    zro_hash,
                    zro_path,
                    zri_path,
                    imports,
                });
            }

            Ok(Manifest { version, entries })
        })();

        unsafe {
            let _ = sys::ZrRustBinding_ManifestSnapshot_Free(raw);
        }
        manifest_result
    }

    pub fn compile(
        &self,
        runtime: &mut Runtime,
        options: &CompileOptions,
    ) -> Result<CompileResult, Error> {
        // TODO: raw 尚无 RAII 守卫；GetCounts 当前仅拒绝空指针，正常路径不触发失败，
        // 若以后增加结果校验，`?` 会跳过 CompileResult_Free，应先统一失败清理。
        let options = sys::ZrRustBindingCompileOptions {
            emitIntermediate: options.emit_intermediate as u8,
            incremental: options.incremental as u8,
        };
        let mut raw = ptr::null_mut();
        check_status(unsafe {
            sys::ZrRustBinding_Project_Compile(runtime.raw, self.raw, &options, &mut raw)
        })?;
        let mut compiled = 0;
        let mut skipped = 0;
        let mut removed = 0;
        check_status(unsafe {
            sys::ZrRustBinding_CompileResult_GetCounts(
                raw,
                &mut compiled,
                &mut skipped,
                &mut removed,
            )
        })?;
        unsafe {
            let _ = sys::ZrRustBinding_CompileResult_Free(raw);
        }
        Ok(CompileResult {
            compiled,
            skipped,
            removed,
        })
    }

    pub fn run(&self, runtime: &mut Runtime, options: &RunOptions) -> Result<Value, Error> {
        let owned = to_sys_run_options(options)?;
        let mut raw = ptr::null_mut();
        check_status(unsafe {
            sys::ZrRustBinding_Project_Run(runtime.raw, self.raw, &owned.sys_options, &mut raw)
        })?;
        Ok(Value { raw })
    }

    pub fn call_module_export(
        &self,
        runtime: &mut Runtime,
        options: &RunOptions,
        module_name: &str,
        export_name: &str,
        arguments: &[Value],
    ) -> Result<Value, Error> {
        let owned = to_sys_run_options(options)?;
        let module_name = string_to_cstring(module_name)?;
        let export_name = string_to_cstring(export_name)?;
        let arg_ptrs = arguments.iter().map(|value| value.raw).collect::<Vec<_>>();
        let empty_arg_ptrs = [ptr::null_mut()];
        let argument_ptrs = module_export_argument_ptrs(&arg_ptrs, &empty_arg_ptrs);
        let mut raw = ptr::null_mut();
        check_status(unsafe {
            sys::ZrRustBinding_Project_CallModuleExport(
                runtime.raw,
                self.raw,
                &owned.sys_options,
                module_name.as_ptr(),
                export_name.as_ptr(),
                argument_ptrs,
                arg_ptrs.len(),
                &mut raw,
            )
        })?;
        Ok(Value { raw })
    }

    pub fn start_session(
        &self,
        runtime: &mut Runtime,
        options: &RunOptions,
    ) -> Result<ProjectSession, Error> {
        let owned = to_sys_run_options(options)?;
        let mut raw = ptr::null_mut();
        check_status(unsafe {
            sys::ZrRustBinding_ProjectSession_Start(
                runtime.raw,
                self.raw,
                &owned.sys_options,
                &mut raw,
            )
        })?;
        Ok(ProjectSession { raw })
    }
}

impl Drop for ProjectWorkspace {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe {
                let _ = sys::ZrRustBinding_ProjectWorkspace_Free(self.raw);
            }
            self.raw = ptr::null_mut();
        }
    }
}

/// 保留单个 VM global 供多次导出调用；Rust 的 &mut self 限定顺序使用，C 导出入口另检查重入。
pub struct ProjectSession {
    raw: *mut sys::ZrRustBindingProjectSession,
}

pub use sys::ZrRustBindingJitStatsV1 as JitStats;

impl ProjectSession {
    /// Cumulative counters for the retained VM. Returns Unsupported when JIT is off.
    #[cfg(not(all(target_arch = "wasm32", target_os = "unknown")))]
    pub fn jit_stats(&self) -> Result<JitStats, Error> {
        let mut stats = JitStats::default();
        check_status(unsafe {
            sys::ZrRustBinding_ProjectSession_JitStatsV1(self.raw, &mut stats)
        })?;
        Ok(stats)
    }

    pub fn call_module_export(
        &mut self,
        module_name: &str,
        export_name: &str,
        arguments: &[Value],
    ) -> Result<Value, Error> {
        let module_name = string_to_cstring(module_name)?;
        let export_name = string_to_cstring(export_name)?;
        let arg_ptrs = arguments.iter().map(|value| value.raw).collect::<Vec<_>>();
        let empty_arg_ptrs = [ptr::null_mut()];
        let argument_ptrs = module_export_argument_ptrs(&arg_ptrs, &empty_arg_ptrs);
        let mut raw = ptr::null_mut();
        check_status(unsafe {
            sys::ZrRustBinding_ProjectSession_CallModuleExport(
                self.raw,
                module_name.as_ptr(),
                export_name.as_ptr(),
                argument_ptrs,
                arg_ptrs.len(),
                &mut raw,
            )
        })?;
        Ok(Value { raw })
    }
}

impl Drop for ProjectSession {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe {
                let _ = sys::ZrRustBinding_ProjectSession_Free(self.raw);
            }
            self.raw = ptr::null_mut();
        }
    }
}

/// host 新值或带 GC root 的 VM 值句柄；普通执行结果可延长 global 生命周期，native self 例外见对应 BUG。
pub struct Value {
    raw: *mut sys::ZrRustBindingValue,
}

impl Value {
    /// Cumulative counters for the retained VM. Returns Unsupported when JIT is off.
    #[cfg(not(all(target_arch = "wasm32", target_os = "unknown")))]
    pub fn jit_stats(&self) -> Result<JitStats, Error> {
        let mut stats = JitStats::default();
        check_status(unsafe { sys::ZrRustBinding_Value_JitStatsV1(self.raw, &mut stats) })?;
        Ok(stats)
    }

    pub fn new_null() -> Result<Self, Error> {
        let mut raw = ptr::null_mut();
        check_status(unsafe { sys::ZrRustBinding_Value_NewNull(&mut raw) })?;
        Ok(Self { raw })
    }

    pub fn new_bool(value: bool) -> Result<Self, Error> {
        let mut raw = ptr::null_mut();
        check_status(unsafe { sys::ZrRustBinding_Value_NewBool(value as u8, &mut raw) })?;
        Ok(Self { raw })
    }

    pub fn new_int(value: i64) -> Result<Self, Error> {
        let mut raw = ptr::null_mut();
        check_status(unsafe { sys::ZrRustBinding_Value_NewInt(value, &mut raw) })?;
        Ok(Self { raw })
    }

    pub fn new_float(value: f64) -> Result<Self, Error> {
        let mut raw = ptr::null_mut();
        check_status(unsafe { sys::ZrRustBinding_Value_NewFloat(value, &mut raw) })?;
        Ok(Self { raw })
    }

    pub fn new_string(value: &str) -> Result<Self, Error> {
        let value = string_to_cstring(value)?;
        let mut raw = ptr::null_mut();
        check_status(unsafe { sys::ZrRustBinding_Value_NewString(value.as_ptr(), &mut raw) })?;
        Ok(Self { raw })
    }

    pub fn new_array() -> Result<Self, Error> {
        let mut raw = ptr::null_mut();
        check_status(unsafe { sys::ZrRustBinding_Value_NewArray(&mut raw) })?;
        Ok(Self { raw })
    }

    pub fn new_object() -> Result<Self, Error> {
        let mut raw = ptr::null_mut();
        check_status(unsafe { sys::ZrRustBinding_Value_NewObject(&mut raw) })?;
        Ok(Self { raw })
    }

    pub fn kind(&self) -> ValueKind {
        match unsafe { sys::ZrRustBinding_Value_GetKind(self.raw) } {
            sys::ZrRustBindingValueKind::ZR_RUST_BINDING_VALUE_KIND_NULL => ValueKind::Null,
            sys::ZrRustBindingValueKind::ZR_RUST_BINDING_VALUE_KIND_BOOL => ValueKind::Bool,
            sys::ZrRustBindingValueKind::ZR_RUST_BINDING_VALUE_KIND_INT => ValueKind::Int,
            sys::ZrRustBindingValueKind::ZR_RUST_BINDING_VALUE_KIND_FLOAT => ValueKind::Float,
            sys::ZrRustBindingValueKind::ZR_RUST_BINDING_VALUE_KIND_STRING => ValueKind::String,
            sys::ZrRustBindingValueKind::ZR_RUST_BINDING_VALUE_KIND_ARRAY => ValueKind::Array,
            sys::ZrRustBindingValueKind::ZR_RUST_BINDING_VALUE_KIND_OBJECT => ValueKind::Object,
            sys::ZrRustBindingValueKind::ZR_RUST_BINDING_VALUE_KIND_FUNCTION => ValueKind::Function,
            sys::ZrRustBindingValueKind::ZR_RUST_BINDING_VALUE_KIND_NATIVE_POINTER => {
                ValueKind::NativePointer
            }
            _ => ValueKind::Unknown,
        }
    }

    pub fn ownership_kind(&self) -> OwnershipKind {
        match unsafe { sys::ZrRustBinding_Value_GetOwnershipKind(self.raw) } {
            sys::ZrRustBindingOwnershipKind::ZR_RUST_BINDING_OWNERSHIP_KIND_UNIQUE => {
                OwnershipKind::Unique
            }
            sys::ZrRustBindingOwnershipKind::ZR_RUST_BINDING_OWNERSHIP_KIND_SHARED => {
                OwnershipKind::Shared
            }
            sys::ZrRustBindingOwnershipKind::ZR_RUST_BINDING_OWNERSHIP_KIND_WEAK => {
                OwnershipKind::Weak
            }
            sys::ZrRustBindingOwnershipKind::ZR_RUST_BINDING_OWNERSHIP_KIND_BORROWED => {
                OwnershipKind::Borrowed
            }
            sys::ZrRustBindingOwnershipKind::ZR_RUST_BINDING_OWNERSHIP_KIND_LOANED => {
                OwnershipKind::Loaned
            }
            _ => OwnershipKind::None,
        }
    }

    pub fn as_bool(&self) -> Result<bool, Error> {
        let mut value = 0u8;
        check_status(unsafe { sys::ZrRustBinding_Value_ReadBool(self.raw, &mut value) })?;
        Ok(value != 0)
    }

    pub fn as_int(&self) -> Result<i64, Error> {
        let mut value = 0i64;
        check_status(unsafe { sys::ZrRustBinding_Value_ReadInt(self.raw, &mut value) })?;
        Ok(value)
    }

    pub fn as_float(&self) -> Result<f64, Error> {
        let mut value = 0.0f64;
        check_status(unsafe { sys::ZrRustBinding_Value_ReadFloat(self.raw, &mut value) })?;
        Ok(value)
    }

    pub fn as_string(&self) -> Result<String, Error> {
        read_string_with(|buffer, len| unsafe {
            sys::ZrRustBinding_Value_ReadString(self.raw, buffer, len)
        })
    }

    pub fn array_len(&self) -> Result<usize, Error> {
        let mut length = 0usize;
        check_status(unsafe { sys::ZrRustBinding_Value_Array_Length(self.raw, &mut length) })?;
        Ok(length)
    }

    pub fn array_get(&self, index: usize) -> Result<Value, Error> {
        let mut raw = ptr::null_mut();
        check_status(unsafe { sys::ZrRustBinding_Value_Array_Get(self.raw, index, &mut raw) })?;
        Ok(Value { raw })
    }

    pub fn array_push(&mut self, value: &Value) -> Result<(), Error> {
        check_status(unsafe { sys::ZrRustBinding_Value_Array_Push(self.raw, value.raw) })
    }

    pub fn object_get(&self, field_name: &str) -> Result<Value, Error> {
        let field_name = string_to_cstring(field_name)?;
        let mut raw = ptr::null_mut();
        check_status(unsafe {
            sys::ZrRustBinding_Value_Object_Get(self.raw, field_name.as_ptr(), &mut raw)
        })?;
        Ok(Value { raw })
    }

    pub fn object_set(&mut self, field_name: &str, value: &Value) -> Result<(), Error> {
        let field_name = string_to_cstring(field_name)?;
        check_status(unsafe {
            sys::ZrRustBinding_Value_Object_Set(self.raw, field_name.as_ptr(), value.raw)
        })
    }
}

impl Drop for Value {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe {
                let _ = sys::ZrRustBinding_Value_Free(self.raw);
            }
            self.raw = ptr::null_mut();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;
    use std::sync::{Mutex, MutexGuard, OnceLock};

    fn acquire_test_lock() -> MutexGuard<'static, ()> {
        static TEST_LOCK: OnceLock<Mutex<()>> = OnceLock::new();

        // The binding layer still carries process-global C state.
        // Keep Rust tests single-threaded within this test binary.
        TEST_LOCK
            .get_or_init(|| Mutex::new(()))
            .lock()
            .expect("rust binding unit tests should acquire the process-global lock")
    }

    #[test]
    fn scaffold_compile_and_run_roundtrip() -> Result<(), Box<dyn std::error::Error>> {
        let _guard = acquire_test_lock();
        let temp = tempfile::tempdir()?;
        let root = temp.path().join("roundtrip_project");
        let workspace = ProjectWorkspace::scaffold(&root, "roundtrip_project")?;
        let main_source = workspace.project_root()?.join("src").join("main.zr");
        fs::write(&main_source, "return \"rust safe roundtrip\";\n")?;
        assert_eq!(
            workspace.project_path()?,
            root.join("roundtrip_project.zrp")
        );
        assert_eq!(workspace.project_root()?, root);
        assert_eq!(workspace.entry_module()?, "main");
        assert_eq!(
            workspace.manifest_path()?,
            root.join("bin").join(".zr_cli_manifest")
        );

        let mut runtime = RuntimeBuilder::standard().build()?;
        let compile = workspace.compile(
            &mut runtime,
            &CompileOptions {
                emit_intermediate: true,
                incremental: true,
            },
        )?;
        assert!(compile.compiled > 0);
        assert_eq!(compile.removed, 0);

        let artifacts = workspace.resolve_artifacts(None)?;
        assert!(artifacts.zro.exists());
        assert!(artifacts.zri.exists());
        let manifest = workspace.load_manifest()?;
        assert_eq!(manifest.version, 4);
        assert_eq!(manifest.entries.len(), 1);
        assert_eq!(manifest.entries[0].module_name, "main");
        assert_eq!(manifest.entries[0].zro_path, artifacts.zro);
        assert_eq!(manifest.entries[0].zri_path, artifacts.zri);
        assert!(manifest.entries[0].imports.is_empty());

        let interp = workspace.run(
            &mut runtime,
            &RunOptions {
                execution_mode: ExecutionMode::Interp,
                ..RunOptions::default()
            },
        )?;
        assert_eq!(interp.kind(), ValueKind::String);
        assert_eq!(interp.ownership_kind(), OwnershipKind::None);
        assert_eq!(interp.as_string()?, "rust safe roundtrip");

        let binary = workspace.run(
            &mut runtime,
            &RunOptions {
                execution_mode: ExecutionMode::Binary,
                ..RunOptions::default()
            },
        )?;
        assert_eq!(binary.kind(), ValueKind::String);
        assert_eq!(binary.ownership_kind(), OwnershipKind::None);
        assert_eq!(binary.as_string()?, "rust safe roundtrip");
        Ok(())
    }

    #[test]
    fn open_missing_project_reports_not_found_error() -> Result<(), Box<dyn std::error::Error>> {
        let _guard = acquire_test_lock();
        let temp = tempfile::tempdir()?;
        let missing = temp.path().join("missing_project.zrp");
        let error = match ProjectWorkspace::open(&missing) {
            Ok(_) => panic!("missing project should fail to open"),
            Err(error) => error,
        };
        assert_eq!(
            error.status,
            sys::ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_NOT_FOUND
        );
        assert!(
            error.message.contains("failed to load project") || error.message.contains("NOT_FOUND")
        );
        Ok(())
    }

    #[test]
    fn bare_runtime_run_is_unsupported() -> Result<(), Box<dyn std::error::Error>> {
        let _guard = acquire_test_lock();
        let temp = tempfile::tempdir()?;
        let root = temp.path().join("bare_runtime_project");
        let workspace = ProjectWorkspace::scaffold(&root, "bare_runtime_project")?;
        fs::write(
            workspace.project_root()?.join("src").join("main.zr"),
            "return 99;\n",
        )?;

        let mut runtime = RuntimeBuilder::bare().build()?;
        let error = match workspace.run(&mut runtime, &RunOptions::default()) {
            Ok(_) => panic!("bare runtime project run should be unsupported"),
            Err(error) => error,
        };
        assert_eq!(
            error.status,
            sys::ZrRustBindingStatus::ZR_RUST_BINDING_STATUS_UNSUPPORTED
        );
        assert!(
            error
                .message
                .contains("bare runtime execution is not implemented yet")
                || error.message.contains("UNSUPPORTED")
        );
        Ok(())
    }

    #[test]
    fn incremental_toggle_prunes_stale_intermediate_and_keeps_binary_run_stable(
    ) -> Result<(), Box<dyn std::error::Error>> {
        let _guard = acquire_test_lock();
        let temp = tempfile::tempdir()?;
        let root = temp.path().join("incremental_toggle_project");
        let workspace = ProjectWorkspace::scaffold(&root, "incremental_toggle_project")?;
        let project_root = workspace.project_root()?;
        fs::write(
            project_root.join("src").join("main.zr"),
            concat!(
                "module main;\n",
                "\n",
                "let decorated = import(\"decorated_user\");\n",
                "\n",
                "return decorated.verify() + decorated.bonus();\n",
            ),
        )?;
        fs::write(
            project_root.join("src").join("decorated_user.zr"),
            concat!(
                "module decorated_user;\n",
                "\n",
                "let decorators = import(\"decorators\");\n",
                "\n",
                "pub fn bonus(): int {\n",
                "    return 16;\n",
                "}\n",
                "\n",
                "pub fn verify(): int {\n",
                "    return 15 + decorators.marker();\n",
                "}\n",
            ),
        )?;
        fs::write(
            project_root.join("src").join("decorators.zr"),
            concat!(
                "module decorators;\n",
                "\n",
                "pub fn marker(): int {\n",
                "    return 0;\n",
                "}\n",
            ),
        )?;

        let mut runtime = RuntimeBuilder::standard().build()?;
        let first_compile = workspace.compile(
            &mut runtime,
            &CompileOptions {
                emit_intermediate: true,
                incremental: true,
            },
        )?;
        assert_eq!(
            first_compile,
            CompileResult {
                compiled: 3,
                skipped: 0,
                removed: 0,
            }
        );

        let main_artifacts = workspace.resolve_artifacts(None)?;
        let decorated_artifacts = workspace.resolve_artifacts(Some("decorated_user"))?;
        let decorators_artifacts = workspace.resolve_artifacts(Some("decorators"))?;
        assert!(main_artifacts.zro.exists());
        assert!(decorated_artifacts.zro.exists());
        assert!(decorators_artifacts.zro.exists());
        assert!(main_artifacts.zri.exists());
        assert!(decorated_artifacts.zri.exists());
        assert!(decorators_artifacts.zri.exists());

        let manifest = workspace.load_manifest()?;
        assert_eq!(manifest.version, 4);
        assert_eq!(manifest.entries.len(), 3);
        let main_entry = manifest
            .entries
            .iter()
            .find(|entry| entry.module_name == "main")
            .unwrap();
        let decorated_entry = manifest
            .entries
            .iter()
            .find(|entry| entry.module_name == "decorated_user")
            .unwrap();
        let decorators_entry = manifest
            .entries
            .iter()
            .find(|entry| entry.module_name == "decorators")
            .unwrap();
        assert_eq!(main_entry.imports, vec!["decorated_user".to_string()]);
        assert_eq!(decorated_entry.imports, vec!["decorators".to_string()]);
        assert!(decorators_entry.imports.is_empty());

        let second_compile = workspace.compile(
            &mut runtime,
            &CompileOptions {
                emit_intermediate: false,
                incremental: true,
            },
        )?;
        assert_eq!(
            second_compile,
            CompileResult {
                compiled: 0,
                skipped: 3,
                removed: 0,
            }
        );
        assert!(main_artifacts.zro.exists());
        assert!(decorated_artifacts.zro.exists());
        assert!(decorators_artifacts.zro.exists());
        assert!(!main_artifacts.zri.exists());
        assert!(!decorated_artifacts.zri.exists());
        assert!(!decorators_artifacts.zri.exists());

        let manifest = workspace.load_manifest()?;
        assert_eq!(manifest.version, 4);
        assert_eq!(manifest.entries.len(), 3);
        let main_entry = manifest
            .entries
            .iter()
            .find(|entry| entry.module_name == "main")
            .unwrap();
        let decorated_entry = manifest
            .entries
            .iter()
            .find(|entry| entry.module_name == "decorated_user")
            .unwrap();
        let decorators_entry = manifest
            .entries
            .iter()
            .find(|entry| entry.module_name == "decorators")
            .unwrap();
        assert_eq!(main_entry.imports, vec!["decorated_user".to_string()]);
        assert_eq!(decorated_entry.imports, vec!["decorators".to_string()]);
        assert!(decorators_entry.imports.is_empty());
        if !main_entry.zri_path.as_os_str().is_empty() {
            assert!(!main_entry.zri_path.exists());
        }
        if !decorated_entry.zri_path.as_os_str().is_empty() {
            assert!(!decorated_entry.zri_path.exists());
        }
        if !decorators_entry.zri_path.as_os_str().is_empty() {
            assert!(!decorators_entry.zri_path.exists());
        }

        let first_binary = workspace.run(
            &mut runtime,
            &RunOptions {
                execution_mode: ExecutionMode::Binary,
                ..RunOptions::default()
            },
        )?;
        assert_eq!(first_binary.kind(), ValueKind::Int);
        assert_eq!(first_binary.as_int()?, 31);

        let third_compile = workspace.compile(
            &mut runtime,
            &CompileOptions {
                emit_intermediate: false,
                incremental: true,
            },
        )?;
        assert_eq!(
            third_compile,
            CompileResult {
                compiled: 0,
                skipped: 3,
                removed: 0,
            }
        );
        assert!(!main_artifacts.zri.exists());
        assert!(!decorated_artifacts.zri.exists());
        assert!(!decorators_artifacts.zri.exists());

        let second_binary = workspace.run(
            &mut runtime,
            &RunOptions {
                execution_mode: ExecutionMode::Binary,
                ..RunOptions::default()
            },
        )?;
        assert_eq!(second_binary.kind(), ValueKind::Int);
        assert_eq!(second_binary.as_int()?, 31);
        Ok(())
    }

    #[test]
    fn named_module_run_preserves_module_name_and_program_args(
    ) -> Result<(), Box<dyn std::error::Error>> {
        let _guard = acquire_test_lock();
        let temp = tempfile::tempdir()?;
        let root = temp.path().join("module_run_project");
        let workspace = ProjectWorkspace::scaffold(&root, "module_run_project")?;
        let project_root = workspace.project_root()?;
        fs::write(
            project_root.join("src").join("main.zr"),
            "module main;\nreturn 17;\n",
        )?;
        fs::create_dir_all(project_root.join("src").join("tools"))?;
        fs::write(
            project_root.join("src").join("tools").join("seed.zr"),
            concat!(
                "module tools.seed;\n",
                "\n",
                "let system = import(\"zr.system\");\n",
                "\n",
                "fn fingerprint(): int {\n",
                "    var count = 0;\n",
                "    var score = 0;\n",
                "    for (var item in system.process.arguments) {\n",
                "        if (count == 0 && item == \"tools.seed\") {\n",
                "            score = score + 100;\n",
                "        } else if (count == 1 && item == \"foo\") {\n",
                "            score = score + 10;\n",
                "        } else if (count == 2 && item == \"bar\") {\n",
                "            score = score + 1;\n",
                "        }\n",
                "        count = count + 1;\n",
                "    }\n",
                "    return count * 1000 + score;\n",
                "}\n",
                "\n",
                "return fingerprint();\n",
            ),
        )?;

        let artifacts = workspace.resolve_artifacts(Some("tools.seed"))?;
        assert_eq!(
            artifacts.zro,
            root.join("bin").join("tools").join("seed.zro")
        );
        assert_eq!(
            artifacts.zri,
            root.join("bin").join("tools").join("seed.zri")
        );

        let mut runtime = RuntimeBuilder::standard().build()?;
        let interp = workspace.run(
            &mut runtime,
            &RunOptions {
                execution_mode: ExecutionMode::Interp,
                module_name: Some("tools.seed".to_string()),
                program_args: vec!["foo".to_string(), "bar".to_string()],
            },
        )?;
        assert_eq!(interp.kind(), ValueKind::Int);
        assert_eq!(interp.as_int()?, 3111);

        let binary = workspace.run(
            &mut runtime,
            &RunOptions {
                execution_mode: ExecutionMode::Binary,
                module_name: Some("tools.seed".to_string()),
                program_args: vec!["foo".to_string(), "bar".to_string()],
            },
        )?;
        assert_eq!(binary.kind(), ValueKind::Int);
        assert_eq!(binary.as_int()?, 3111);
        Ok(())
    }

    #[test]
    fn owned_array_and_object_accessors_roundtrip() -> Result<(), Box<dyn std::error::Error>> {
        let _guard = acquire_test_lock();
        let mut array = Value::new_array()?;
        assert_eq!(array.kind(), ValueKind::Array);
        assert_eq!(array.ownership_kind(), OwnershipKind::None);
        array.array_push(&Value::new_int(7)?)?;
        array.array_push(&Value::new_int(11)?)?;
        assert_eq!(array.array_len()?, 2);
        let fetched = array.array_get(1)?;
        assert_eq!(fetched.kind(), ValueKind::Int);
        assert_eq!(fetched.ownership_kind(), OwnershipKind::None);
        assert_eq!(fetched.as_int()?, 11);

        let mut object = Value::new_object()?;
        assert_eq!(object.kind(), ValueKind::Object);
        assert_eq!(object.ownership_kind(), OwnershipKind::None);
        object.object_set("label", &Value::new_string("binding-object")?)?;
        let field = object.object_get("label")?;
        assert_eq!(field.kind(), ValueKind::String);
        assert_eq!(field.ownership_kind(), OwnershipKind::None);
        assert_eq!(field.as_string()?, "binding-object");
        Ok(())
    }

    #[test]
    fn scalar_value_kind_and_ownership_metadata_roundtrip() -> Result<(), Box<dyn std::error::Error>>
    {
        let _guard = acquire_test_lock();
        let null_value = Value::new_null()?;
        assert_eq!(null_value.kind(), ValueKind::Null);
        assert_eq!(null_value.ownership_kind(), OwnershipKind::None);

        let bool_value = Value::new_bool(true)?;
        assert_eq!(bool_value.kind(), ValueKind::Bool);
        assert_eq!(bool_value.ownership_kind(), OwnershipKind::None);
        assert!(bool_value.as_bool()?);

        let int_value = Value::new_int(42)?;
        assert_eq!(int_value.kind(), ValueKind::Int);
        assert_eq!(int_value.ownership_kind(), OwnershipKind::None);
        assert_eq!(int_value.as_int()?, 42);

        let float_value = Value::new_float(3.5)?;
        assert_eq!(float_value.kind(), ValueKind::Float);
        assert_eq!(float_value.ownership_kind(), OwnershipKind::None);
        assert!((float_value.as_float()? - 3.5).abs() < 1e-9);

        let string_value = Value::new_string("owned-metadata")?;
        assert_eq!(string_value.kind(), ValueKind::String);
        assert_eq!(string_value.ownership_kind(), OwnershipKind::None);
        assert_eq!(string_value.as_string()?, "owned-metadata");
        Ok(())
    }

    #[test]
    fn call_module_export_roundtrip() -> Result<(), Box<dyn std::error::Error>> {
        let _guard = acquire_test_lock();
        let temp = tempfile::tempdir()?;
        let root = temp.path().join("call_export_project");
        let workspace = ProjectWorkspace::scaffold(&root, "call_export_project")?;
        let mut runtime = RuntimeBuilder::standard().build()?;
        let result = workspace.call_module_export(
            &mut runtime,
            &RunOptions::default(),
            "zr.math",
            "sqrt",
            &[Value::new_float(9.0)?],
        )?;

        assert_eq!(result.kind(), ValueKind::Float);
        assert_eq!(result.ownership_kind(), OwnershipKind::None);
        assert!((result.as_float()? - 3.0).abs() < 1e-9);
        Ok(())
    }

    #[test]
    fn call_module_export_accepts_empty_argument_slice() -> Result<(), Box<dyn std::error::Error>> {
        let _guard = acquire_test_lock();
        let temp = tempfile::tempdir()?;
        let root = temp.path().join("empty_export_args_project");
        let workspace = ProjectWorkspace::scaffold(&root, "empty_export_args_project")?;
        fs::write(
            workspace.project_root()?.join("src").join("main.zr"),
            concat!(
                "module main;\n",
                "\n",
                "pub fn emptyArgs(): string {\n",
                "    return \"empty-args\";\n",
                "}\n",
                "\n",
                "return 0;\n",
            ),
        )?;

        let mut runtime = RuntimeBuilder::standard().build()?;
        workspace.compile(&mut runtime, &CompileOptions::default())?;
        let result = workspace.call_module_export(
            &mut runtime,
            &RunOptions::default(),
            "main",
            "emptyArgs",
            &[],
        )?;

        assert_eq!(result.kind(), ValueKind::String);
        assert_eq!(result.as_string()?, "empty-args");
        Ok(())
    }

    #[test]
    fn project_session_preserves_module_state_between_export_calls(
    ) -> Result<(), Box<dyn std::error::Error>> {
        let _guard = acquire_test_lock();
        let temp = tempfile::tempdir()?;
        let root = temp.path().join("session_state_project");
        let workspace = ProjectWorkspace::scaffold(&root, "session_state_project")?;
        fs::write(
            workspace.project_root()?.join("src").join("main.zr"),
            concat!(
                "module main;\n",
                "\n",
                "var savedState = \"created\";\n",
                "\n",
                "pub fn activate(): void {\n",
                "    savedState = savedState + \":activated\";\n",
                "}\n",
                "\n",
                "pub fn saveState(): string {\n",
                "    return savedState;\n",
                "}\n",
                "\n",
                "pub fn restoreState(state: string): void {\n",
                "    savedState = state + \":restored\";\n",
                "}\n",
                "\n",
                "return 0;\n",
            ),
        )?;

        let mut runtime = RuntimeBuilder::standard().build()?;
        let mut session = workspace.start_session(&mut runtime, &RunOptions::default())?;
        session.call_module_export("main", "activate", &[])?;

        let activated = session.call_module_export("main", "saveState", &[])?;
        assert_eq!(activated.kind(), ValueKind::String);
        assert_eq!(activated.as_string()?, "created:activated");

        let restored_arg = Value::new_string("hot")?;
        session.call_module_export("main", "restoreState", &[restored_arg])?;

        let restored = session.call_module_export("main", "saveState", &[])?;
        assert_eq!(restored.kind(), ValueKind::String);
        assert_eq!(restored.as_string()?, "hot:restored");
        Ok(())
    }

    #[test]
    fn project_session_gc_step_reports_cross_boundary_roots(
    ) -> Result<(), Box<dyn std::error::Error>> {
        let _guard = acquire_test_lock();
        let temp = tempfile::tempdir()?;
        let root = temp.path().join("session_gc_project");
        let workspace = ProjectWorkspace::scaffold(&root, "session_gc_project")?;
        fs::write(
            workspace.project_root()?.join("src").join("main.zr"),
            concat!(
                "module main;\n",
                "\n",
                "pub fn retainedValue(): string {\n",
                "    return \"rooted\";\n",
                "}\n",
                "\n",
                "return 0;\n",
            ),
        )?;

        let mut runtime = RuntimeBuilder::standard().build()?;
        let mut session = workspace.start_session(&mut runtime, &RunOptions::default())?;
        let retained = session.call_module_export("main", "retainedValue", &[])?;
        let rooted = session.gc_step(1_000)?;
        assert_eq!(rooted.cross_boundary_reference_count, 1);
        assert!(rooted.root_count >= rooted.cross_boundary_reference_count);

        drop(retained);
        let released = session.gc_step(1_000)?;
        assert_eq!(released.cross_boundary_reference_count, 0);
        Ok(())
    }
}
