/* A source async callable executes on a VM stack of its own, in the caller's GC
 * domain. At a pending await the interpreter returns to the scheduler without
 * unwinding the frame. No native stack address is saved across polls. */
typedef struct ZrSourceTask {
    struct ZrSourceTask *next;
    SZrState *vm;
    SZrGcNativeCallPin taskPin;
    SZrObject *task;
    TZrBool started;
    TZrBool queued;
} ZrSourceTask;

static void source_task_free(SZrGlobalState *global, ZrSourceTask *task) {
    if (task->vm) {
        if (task->vm->callInfoList && ZR_CALL_INFO_IS_VM(task->vm->callInfoList))
            ZrCore_ExecutionBudget_UnwindVmFrames(task->vm);
        ZrCore_State_Free(global, task->vm);
    }
    ZrCore_Gc_NativeCallUnpin(global, &task->taskPin);
    free(task);
}

static void source_tasks_shutdown(SZrGlobalState *global, TZrPtr list) {
    ZrSourceTask *task = list;
    global->sourceTasks = ZR_NULL;
    while (task) {
        ZrSourceTask *next = task->next;
        source_task_free(global, task);
        task = next;
    }
}

static void source_task_remove(SZrState *state, ZrSourceTask *task) {
    ZrSourceTask *prev = ZR_NULL;
    if (!ZrCore_GcDomain_SharedMutationBegin(state)) return;
    for (ZrSourceTask *it = state->global->sourceTasks; it; it = it->next) {
        if (it == task) {
            if (prev) prev->next = it->next;
            else state->global->sourceTasks = it->next;
            break;
        }
        prev = it;
    }
    ZrCore_GcDomain_MutationEnd(state, ZR_TRUE);
    source_task_free(state->global, task);
}

static void source_task_execute(SZrState *vm, TZrPtr data) {
    ZrSourceTask *task = data;
    if (!task->started) {
        /* Slot one is the traced expression register when the poll is suspended. */
        TZrStackValuePointer entry = vm->stackBase.valuePointer + 2;
        const SZrTypeValue *closure = task_runtime_get_field_value(vm, task->task, kTaskCallableField);
        if (!closure) ZrCore_Debug_RunError(vm, "Missing async body");
        ZrCore_Stack_CopyValue(vm, entry, closure);
        vm->stackTop.valuePointer = entry + 1;
        vm->sourceTaskFrame = ZrCore_Function_PreCall(vm, entry, 1, entry);
        if (!vm->sourceTaskFrame) ZrCore_Debug_RunError(vm, "Invalid async body");
        vm->sourceTaskFrame->callStatus = ZR_CALL_STATUS_CREATE_FRAME;
        task->started = ZR_TRUE;
    }
    ZrCore_Execute(vm, vm->sourceTaskFrame);
}

static TZrBool source_task_poll_operand(SZrState *state, const SZrTypeValue *operand,
                                         SZrTypeValue *result, TZrBool *pending) {
    if (operand->type != ZR_VALUE_TYPE_OBJECT || !operand->value.object) return ZR_FALSE;
    SZrObject *task = ZR_CAST_OBJECT(state, operand->value.object);
    if (!task->prototype || !(task->prototype->protocolMask & ZR_PROTOCOL_BIT(ZR_PROTOCOL_ID_TASK_HANDLE))) return ZR_FALSE;
    SZrObject *owner = task_runtime_get_object_field(state, task, kTaskSchedulerOwnerField);
    if (!owner) return ZR_FALSE;
    if (!ZrLibrary_TaskRuntime_IsTaskComplete(state, task)) {
        /* On the initial pending poll always yield. Provider joins belong to
         * the resumed poll; cooperative work advances through its own queue. */
        if (!state->sourceTaskPending || !task_runtime_get_field_value(state, owner, kTaskProviderAwaitRegistrationField)) {
            *pending = ZR_TRUE;
            return ZR_TRUE;
        }
    }
    state->sourceTaskPending = ZR_FALSE;
    if (!ZrLibrary_TaskRuntime_AwaitProviderTask(state, owner, task, ZR_NULL)) return ZR_FALSE;
    TZrInt64 status = task_runtime_get_int_field(state, task, kTaskStatusField, ZR_VM_TASK_STATUS_CREATED);
    if (status == ZR_VM_TASK_STATUS_FAULTED) {
        const SZrTypeValue *error = task_runtime_get_field_value(state, task, kTaskErrorField);
        if (!error || !ZrCore_Exception_NormalizeThrownValue(state, error, state->callInfoList,
                                                              ZR_THREAD_STATUS_EXCEPTION_ERROR))
            ZrCore_Exception_NormalizeStatus(state, ZR_THREAD_STATUS_EXCEPTION_ERROR);
        return ZR_FALSE;
    }
    if (status != ZR_VM_TASK_STATUS_COMPLETED) { *pending = ZR_TRUE; return ZR_TRUE; }
    return task_runtime_copy_value_or_null(state, task_runtime_get_field_value(state, task, kTaskResultField), result);
}

static TZrBool source_task_drive(SZrState *caller, SZrObject *scheduler, ZrSourceTask *task) {
    SZrState *vm = task->vm;
    TZrBool pumping = task_runtime_get_bool_field(caller, scheduler, kTaskIsPumpingField, ZR_FALSE);
    if (!pumping) task_runtime_set_bool_field(caller, scheduler, kTaskIsPumpingField, ZR_TRUE);
    vm->executionBudget = caller->executionBudget;
    EZrThreadStatus status = ZrCore_GcDomain_RunChild(caller, vm, source_task_execute, task);
    vm->executionBudget = ZR_NULL;
    scheduler = task_runtime_get_object_field(caller, task->task, kTaskSchedulerOwnerField);
    if (!pumping) task_runtime_set_bool_field(caller, scheduler, kTaskIsPumpingField, ZR_FALSE);
    if (status == ZR_THREAD_STATUS_FINE) status = vm->threadStatus;
    if (status == ZR_THREAD_STATUS_FINE && vm->sourceTaskPending) {
        SZrTypeValue value;
        task_runtime_finish_object(caller, &value, task->task);
        SZrObject *queue = task_runtime_scheduler_queue(caller, scheduler);
        /* Publish the resumable activation before exposing its queue entry. */
        task_runtime_set_int_field(caller, task->task, kTaskStatusField, ZR_VM_TASK_STATUS_SUSPENDED);
        if (queue && ZrCore_GcDomain_SharedMutationBegin(caller)) {
            task->queued = ZR_TRUE;
            TZrBool enqueued = ZrLib_Array_PushValue(caller, queue, &value);
            if (!enqueued) task->queued = ZR_FALSE;
            ZrCore_GcDomain_MutationEnd(caller, ZR_TRUE);
            if (enqueued) return ZR_TRUE;
        }
        status = ZR_THREAD_STATUS_MEMORY_ERROR;
    }
    if (status != ZR_THREAD_STATUS_FINE) {
        if (!vm->hasCurrentException) ZrCore_Exception_NormalizeStatus(vm, status);
        task_runtime_set_value_field(caller, task->task, kTaskErrorField, &vm->currentException);
        task_runtime_set_int_field(caller, task->task, kTaskStatusField, ZR_VM_TASK_STATUS_FAULTED);
    } else {
        task_runtime_set_value_field(caller, task->task, kTaskResultField, &(vm->stackBase.valuePointer + 2)->value);
        task_runtime_set_int_field(caller, task->task, kTaskStatusField, ZR_VM_TASK_STATUS_COMPLETED);
    }
    task_runtime_set_null_field(caller, task->task, kTaskCallableField);
    source_task_remove(caller, task);
    return ZR_TRUE;
}

static TZrBool source_task_resume_queued(SZrState *state, SZrObject *scheduler, SZrObject *handle, TZrBool *handled) {
    ZrSourceTask *found = ZR_NULL;
    if (!ZrCore_GcDomain_SharedMutationBegin(state)) return ZR_FALSE;
    for (ZrSourceTask *it = state->global->sourceTasks; it; it=it->next) {
        if (it->task == handle && it->queued) { found = it; it->queued = ZR_FALSE; break; }
    }
    ZrCore_GcDomain_MutationEnd(state, ZR_TRUE);
    *handled = found != ZR_NULL;
    return !found || source_task_drive(state, scheduler, found);
}

static TZrBool source_task_start_pinned(SZrState *state, const SZrTypeValue *body, SZrTypeValue *result) {
    SZrObject *scheduler = task_runtime_ensure_current_scheduler(state);
    if (!scheduler || !task_runtime_create_task_handle(state, scheduler, body, result)) return ZR_FALSE;
    ZrSourceTask *task = calloc(1, sizeof(*task));
    if (!task) return ZR_FALSE;
    task->task = ZR_CAST_OBJECT(state, result->value.object);
    if (!ZrCore_Gc_NativeCallPinObject(state, result->value.object, &task->taskPin)) { free(task); return ZR_FALSE; }
    task->vm = ZrCore_State_New(state->global);
    if (!task->vm || !ZrCore_State_MutatorLaunch(task->vm)) { source_task_free(state->global, task); return ZR_FALSE; }
    ZrCore_State_MutatorExit(task->vm);
    if (!ZrCore_GcDomain_SharedMutationBegin(state)) { source_task_free(state->global, task); return ZR_FALSE; }
    task->next = state->global->sourceTasks;
    state->global->sourceTasks = task;
    ZrCore_GcDomain_MutationEnd(state, ZR_TRUE);
    return source_task_drive(state, scheduler, task);
}

typedef struct ZrSourceTaskStartRequest {
    SZrTypeValue body;
    SZrTypeValue *result;
    TZrBool success;
} ZrSourceTaskStartRequest;

static void source_task_start_body(SZrState *state, TZrPtr data) {
    ZrSourceTaskStartRequest *r = data;
    r->success = source_task_start_pinned(state, &r->body, r->result);
}

static TZrBool source_task_start(SZrState *state, const SZrTypeValue *body, SZrTypeValue *result) {
    if (body->isNative || !body->value.object ||
        (body->type != ZR_VALUE_TYPE_CLOSURE && body->type != ZR_VALUE_TYPE_FUNCTION)) return ZR_FALSE;
    ZrSourceTaskStartRequest r = {*body, result, ZR_FALSE};
    SZrGcNativeCallPin pin;
    if (!ZrCore_Gc_NativeCallPinValue(state, &r.body, &pin)) return ZR_FALSE;
    EZrThreadStatus status = ZrCore_Exception_TryRun(state, source_task_start_body, &r);
    ZrCore_Gc_NativeCallUnpin(state->global, &pin);
    if (status != ZR_THREAD_STATUS_FINE) ZrCore_Exception_Throw(state, status);
    return r.success;
}
