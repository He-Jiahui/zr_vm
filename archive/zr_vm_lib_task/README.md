# Historical task provider

This source tree predates the core `zr.task` scheduler. The root build and native registry do not use it. The active task implementation is registered by `ZrCore_TaskRuntime_RegisterBuiltins`; thread-backed scheduling lives in `zr_vm_lib_thread`. Historical review ledgers refer to the original `zr_vm_lib_task/` paths at their respective revisions.
