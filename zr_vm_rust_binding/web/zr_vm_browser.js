// Connects a Rust module built for wasm32-unknown-unknown to the VM's Emscripten module.
// zr_vm_rust_binding_sys imports this file as "./zr_vm_browser.js", so serve it next to the
// script that wasm-bindgen generates. Each module keeps its own memory; the Rust side
// decides what to copy, and this file does the copying.
//
//   import init from './game.js';
//   import { connect } from './zr_vm_browser.js';
//   const rust = await init();
//   connect(await createZrRuntimeModule(), rust);

let vm = null;
let rust = null;
let rustBytes = new Uint8Array(0);
let callbacks = [];

/** Joins the two modules. Call it once, before the Rust module uses the VM. */
export function connect(vmModule, rustExports) {
    if (vm) throw new Error('a VM module is already connected');
    // The order matches the constants in src/web/callbacks.rs.
    callbacks = [
        vmModule.addFunction((context, thunk, out) => rustExports.zr_vm_browser_call(context, thunk, out), 'iiii'),
        vmModule.addFunction((thunk) => rustExports.zr_vm_browser_destroy(thunk), 'vi'),
        vmModule.addFunction((argument, visit) => rustExports.zr_vm_browser_visit_argument(argument, visit), 'iii'),
        vmModule.addFunction((text, length, visit) => rustExports.zr_vm_browser_visit_string(text, length, visit), 'iiii'),
    ];
    rust = rustExports;
    vm = vmModule;
}

/** The Rust module's memory. Growing it replaces the buffer. */
function rustMemory() {
    if (rustBytes.buffer !== rust.memory.buffer) rustBytes = new Uint8Array(rust.memory.buffer);
    return rustBytes;
}

function copy(target, to, source, from, length) {
    to >>>= 0;
    from >>>= 0;
    length >>>= 0;
    // Most copies are one handle or number, where a loop beats creating a view.
    if (length <= 16) {
        for (let index = 0; index < length; index++) target[to + index] = source[from + index];
    } else {
        target.set(source.subarray(from, from + length), to);
    }
}

export const vm_connected = () => (vm ? 1 : 0);
export const vm_malloc = (size) => vm._malloc(size);
export const vm_free = (pointer) => vm._free(pointer);
export const vm_callback = (kind) => callbacks[kind];
export const vm_write = (to, from, length) => copy(vm.HEAPU8, to, rustMemory(), from, length);
export const vm_read = (to, from, length) => copy(rustMemory(), to, vm.HEAPU8, from, length);

/** Length of a zero-terminated string in the VM, at most `limit`. */
export function vm_text_length(pointer, limit) {
    pointer >>>= 0;
    limit >>>= 0;
    const end = vm.HEAPU8.indexOf(0, pointer);
    return end < 0 ? limit : Math.min(end - pointer, limit);
}

export function vm_write_file(path, pathLength, bytes, length) {
    if (!vm) return 0;
    const slice = (pointer, size) => rustMemory().slice(pointer >>> 0, (pointer >>> 0) + (size >>> 0));
    try {
        const name = new TextDecoder().decode(slice(path, pathLength));
        const directory = name.slice(0, Math.max(0, name.lastIndexOf('/')));
        if (directory) vm.FS.mkdirTree(directory);
        vm.FS.writeFile(name, slice(bytes, length));
        return 1;
    } catch (error) {
        console.error(`could not write a file for the VM: ${error}`);
        return 0;
    }
}

function forward(name) {
    const key = `_${name}`;
    // The longest function takes eight arguments. A wasm export ignores the rest.
    return (a, b, c, d, e, f, g, h) => vm[key](a, b, c, d, e, f, g, h);
}

export const ZrRustBinding_GetLastErrorInfo = forward('ZrRustBinding_GetLastErrorInfo');
export const ZrRustBinding_Runtime_NewBare = forward('ZrRustBinding_Runtime_NewBare');
export const ZrRustBinding_Runtime_NewStandard = forward('ZrRustBinding_Runtime_NewStandard');
export const ZrRustBinding_Runtime_Free = forward('ZrRustBinding_Runtime_Free');
export const ZrRustBinding_Project_Scaffold = forward('ZrRustBinding_Project_Scaffold');
export const ZrRustBinding_Project_Open = forward('ZrRustBinding_Project_Open');
export const ZrRustBinding_ProjectWorkspace_Free = forward('ZrRustBinding_ProjectWorkspace_Free');
export const ZrRustBinding_ProjectWorkspace_GetProjectPath = forward('ZrRustBinding_ProjectWorkspace_GetProjectPath');
export const ZrRustBinding_ProjectWorkspace_GetProjectRoot = forward('ZrRustBinding_ProjectWorkspace_GetProjectRoot');
export const ZrRustBinding_ProjectWorkspace_GetManifestPath = forward('ZrRustBinding_ProjectWorkspace_GetManifestPath');
export const ZrRustBinding_ProjectWorkspace_GetEntryModule = forward('ZrRustBinding_ProjectWorkspace_GetEntryModule');
export const ZrRustBinding_ProjectWorkspace_ResolveArtifacts = forward('ZrRustBinding_ProjectWorkspace_ResolveArtifacts');
export const ZrRustBinding_ProjectWorkspace_LoadManifest = forward('ZrRustBinding_ProjectWorkspace_LoadManifest');
export const ZrRustBinding_ManifestSnapshot_GetVersion = forward('ZrRustBinding_ManifestSnapshot_GetVersion');
export const ZrRustBinding_ManifestSnapshot_GetEntryCount = forward('ZrRustBinding_ManifestSnapshot_GetEntryCount');
export const ZrRustBinding_ManifestSnapshot_FindEntry = forward('ZrRustBinding_ManifestSnapshot_FindEntry');
export const ZrRustBinding_ManifestSnapshot_GetEntryModuleName = forward('ZrRustBinding_ManifestSnapshot_GetEntryModuleName');
export const ZrRustBinding_ManifestSnapshot_GetEntrySourceHash = forward('ZrRustBinding_ManifestSnapshot_GetEntrySourceHash');
export const ZrRustBinding_ManifestSnapshot_GetEntryZroHash = forward('ZrRustBinding_ManifestSnapshot_GetEntryZroHash');
export const ZrRustBinding_ManifestSnapshot_GetEntryZroPath = forward('ZrRustBinding_ManifestSnapshot_GetEntryZroPath');
export const ZrRustBinding_ManifestSnapshot_GetEntryZriPath = forward('ZrRustBinding_ManifestSnapshot_GetEntryZriPath');
export const ZrRustBinding_ManifestSnapshot_GetEntryImportCount = forward('ZrRustBinding_ManifestSnapshot_GetEntryImportCount');
export const ZrRustBinding_ManifestSnapshot_GetEntryImport = forward('ZrRustBinding_ManifestSnapshot_GetEntryImport');
export const ZrRustBinding_ManifestSnapshot_Free = forward('ZrRustBinding_ManifestSnapshot_Free');
export const ZrRustBinding_Project_Compile = forward('ZrRustBinding_Project_Compile');
export const ZrRustBinding_CompileResult_GetCounts = forward('ZrRustBinding_CompileResult_GetCounts');
export const ZrRustBinding_CompileResult_Free = forward('ZrRustBinding_CompileResult_Free');
export const ZrRustBinding_Project_Run = forward('ZrRustBinding_Project_Run');
export const ZrRustBinding_Project_CallModuleExport = forward('ZrRustBinding_Project_CallModuleExport');
export const ZrRustBinding_ProjectSession_Start = forward('ZrRustBinding_ProjectSession_Start');
export const ZrRustBinding_ProjectSession_CallModuleExport = forward('ZrRustBinding_ProjectSession_CallModuleExport');
export const ZrRustBinding_ProjectSession_GcStep = forward('ZrRustBinding_ProjectSession_GcStep');
export const ZrRustBinding_ProjectSession_Free = forward('ZrRustBinding_ProjectSession_Free');
export const ZrRustBinding_Value_NewNull = forward('ZrRustBinding_Value_NewNull');
export const ZrRustBinding_Value_NewBool = forward('ZrRustBinding_Value_NewBool');
export const ZrRustBinding_Value_NewInt = forward('ZrRustBinding_Value_NewInt');
export const ZrRustBinding_Value_NewFloat = forward('ZrRustBinding_Value_NewFloat');
export const ZrRustBinding_Value_NewString = forward('ZrRustBinding_Value_NewString');
export const ZrRustBinding_Value_NewArray = forward('ZrRustBinding_Value_NewArray');
export const ZrRustBinding_Value_NewObject = forward('ZrRustBinding_Value_NewObject');
export const ZrRustBinding_Value_Free = forward('ZrRustBinding_Value_Free');
export const ZrRustBinding_Value_GetKind = forward('ZrRustBinding_Value_GetKind');
export const ZrRustBinding_Value_GetOwnershipKind = forward('ZrRustBinding_Value_GetOwnershipKind');
export const ZrRustBinding_Value_ReadBool = forward('ZrRustBinding_Value_ReadBool');
export const ZrRustBinding_Value_ReadInt = forward('ZrRustBinding_Value_ReadInt');
export const ZrRustBinding_Value_ReadFloat = forward('ZrRustBinding_Value_ReadFloat');
export const ZrRustBinding_Value_ReadString = forward('ZrRustBinding_Value_ReadString');
export const ZrRustBinding_Value_Array_Length = forward('ZrRustBinding_Value_Array_Length');
export const ZrRustBinding_Value_Array_Get = forward('ZrRustBinding_Value_Array_Get');
export const ZrRustBinding_Value_Array_Push = forward('ZrRustBinding_Value_Array_Push');
export const ZrRustBinding_Value_Object_Get = forward('ZrRustBinding_Value_Object_Get');
export const ZrRustBinding_Value_Object_Set = forward('ZrRustBinding_Value_Object_Set');
export const ZrRustBinding_NativeModuleBuilder_New = forward('ZrRustBinding_NativeModuleBuilder_New');
export const ZrRustBinding_NativeModuleBuilder_SetDocumentation = forward('ZrRustBinding_NativeModuleBuilder_SetDocumentation');
export const ZrRustBinding_NativeModuleBuilder_SetModuleVersion = forward('ZrRustBinding_NativeModuleBuilder_SetModuleVersion');
export const ZrRustBinding_NativeModuleBuilder_SetTypeHintsJson = forward('ZrRustBinding_NativeModuleBuilder_SetTypeHintsJson');
export const ZrRustBinding_NativeModuleBuilder_SetRuntimeRequirements = forward('ZrRustBinding_NativeModuleBuilder_SetRuntimeRequirements');
export const ZrRustBinding_NativeModuleBuilder_AddTypeHint = forward('ZrRustBinding_NativeModuleBuilder_AddTypeHint');
export const ZrRustBinding_NativeModuleBuilder_AddModuleLink = forward('ZrRustBinding_NativeModuleBuilder_AddModuleLink');
export const ZrRustBinding_NativeModuleBuilder_AddConstant = forward('ZrRustBinding_NativeModuleBuilder_AddConstant');
export const ZrRustBinding_NativeModuleBuilder_AddFunction = forward('ZrRustBinding_NativeModuleBuilder_AddFunction');
export const ZrRustBinding_NativeModuleBuilder_AddType = forward('ZrRustBinding_NativeModuleBuilder_AddType');
export const ZrRustBinding_NativeModuleBuilder_Build = forward('ZrRustBinding_NativeModuleBuilder_Build');
export const ZrRustBinding_NativeModuleBuilder_Free = forward('ZrRustBinding_NativeModuleBuilder_Free');
export const ZrRustBinding_NativeModule_Free = forward('ZrRustBinding_NativeModule_Free');
export const ZrRustBinding_Runtime_RegisterNativeModule = forward('ZrRustBinding_Runtime_RegisterNativeModule');
export const ZrRustBinding_RuntimeNativeModuleRegistration_Free = forward('ZrRustBinding_RuntimeNativeModuleRegistration_Free');
export const ZrRustBinding_NativeCallContext_GetModuleName = forward('ZrRustBinding_NativeCallContext_GetModuleName');
export const ZrRustBinding_NativeCallContext_GetTypeName = forward('ZrRustBinding_NativeCallContext_GetTypeName');
export const ZrRustBinding_NativeCallContext_GetCallableName = forward('ZrRustBinding_NativeCallContext_GetCallableName');
export const ZrRustBinding_NativeCallContext_GetArgumentCount = forward('ZrRustBinding_NativeCallContext_GetArgumentCount');
export const ZrRustBinding_NativeCallContext_SetErrorMessage = forward('ZrRustBinding_NativeCallContext_SetErrorMessage');
export const ZrRustBinding_NativeCallContext_CheckArity = forward('ZrRustBinding_NativeCallContext_CheckArity');
export const ZrRustBinding_NativeCallContext_WithArgument = forward('ZrRustBinding_NativeCallContext_WithArgument');
export const ZrRustBinding_NativeArgumentView_GetKind = forward('ZrRustBinding_NativeArgumentView_GetKind');
export const ZrRustBinding_NativeArgumentView_ReadBool = forward('ZrRustBinding_NativeArgumentView_ReadBool');
export const ZrRustBinding_NativeArgumentView_ReadInt = forward('ZrRustBinding_NativeArgumentView_ReadInt');
export const ZrRustBinding_NativeArgumentView_ReadFloat = forward('ZrRustBinding_NativeArgumentView_ReadFloat');
export const ZrRustBinding_NativeArgumentView_ByteArrayLength = forward('ZrRustBinding_NativeArgumentView_ByteArrayLength');
export const ZrRustBinding_NativeArgumentView_ByteArrayGet = forward('ZrRustBinding_NativeArgumentView_ByteArrayGet');
export const ZrRustBinding_NativeArgumentView_WithString = forward('ZrRustBinding_NativeArgumentView_WithString');
export const ZrRustBinding_NativeArgumentView_WithField = forward('ZrRustBinding_NativeArgumentView_WithField');
export const ZrRustBinding_NativeCallContext_GetSelf = forward('ZrRustBinding_NativeCallContext_GetSelf');
export const ZrRustBinding_ExecutionNowMicros = forward('ZrRustBinding_ExecutionNowMicros');
export const ZrRustBinding_CancellationToken_New = forward('ZrRustBinding_CancellationToken_New');
export const ZrRustBinding_CancellationToken_Cancel = forward('ZrRustBinding_CancellationToken_Cancel');
export const ZrRustBinding_CancellationToken_IsCancelled = forward('ZrRustBinding_CancellationToken_IsCancelled');
export const ZrRustBinding_CancellationToken_Free = forward('ZrRustBinding_CancellationToken_Free');
export const ZrRustBinding_ProjectSession_CallModuleExportWithBudget = forward('ZrRustBinding_ProjectSession_CallModuleExportWithBudget');
export const ZrRustBinding_ProjectSession_Checkpoint = forward('ZrRustBinding_ProjectSession_Checkpoint');
export const ZrRustBinding_ProjectSession_Rollback = forward('ZrRustBinding_ProjectSession_Rollback');
export const ZrRustBinding_ProjectSessionCheckpoint_Free = forward('ZrRustBinding_ProjectSessionCheckpoint_Free');
