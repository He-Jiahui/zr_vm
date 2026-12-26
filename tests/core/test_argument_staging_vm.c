#include <stdio.h>
#include <string.h>
#include "runtime_support.h"
#include "zr_vm_core/memory.h"
#include "zr_vm_core/object.h"
#include "zr_vm_core/ownership.h"
#include "zr_vm_core/profile.h"
#include "zr_vm_core/stack.h"
#include "zr_vm_core/string.h"

#define REQUIRE(condition) do { if (!(condition)) { \
    fprintf(stderr,"FAIL actual VM consumer:%d: %s\n",__LINE__,#condition); \
    ZrCore_Profile_SetCurrentState(ZR_NULL); return 1; } } while(0)

static int layout(SZrState *state, SZrFunction *function, unsigned n, unsigned parameters) {
    SZrFunctionFrameSlotLayout *slots = ZrCore_Memory_RawMallocWithType(state->global,
            n*sizeof(*slots),ZR_MEMORY_NATIVE_TYPE_FUNCTION);
    if(slots == ZR_NULL) return 0;
    memset(slots,0,n*sizeof(*slots));
    function->stackSize=n;function->parameterCount=parameters;
    function->frameByteSize=2u*n*sizeof(SZrTypeValueOnStack);
    function->frameByteAlign=_Alignof(SZrTypeValueOnStack);
    function->frameSlotLayouts=slots;function->frameSlotLayoutLength=n;
    for(unsigned i=0;i<n;++i) {
        slots[i].stackSlot=i;
        slots[i].byteOffset=(n+i)*sizeof(SZrTypeValueOnStack);
        slots[i].byteSize=sizeof(SZrTypeValue);slots[i].byteAlign=_Alignof(SZrTypeValue);
        slots[i].slotKind=ZR_FUNCTION_FRAME_SLOT_KIND_VALUE;
        slots[i].isParameter=(TZrBool)(i<parameters);
    }
    ZrCore_Function_FinalizeDirectFrameValueSlots(function);
    return 1;
}

/* Enter a two-parameter callee with caller slots 3 and 4, staged as the interpreter does. */
static SZrCallInfo *enter_pair(SZrState *state, SZrCallInfo *previous, SZrFunction *caller, SZrFunction *callee,
                               TZrStackValuePointer callerFrameBase, TZrStackValuePointer callBase) {
    TZrStackValuePointer packed=callerFrameBase+caller->stackSize+3u;
    state->callInfoList=previous;
    state->stackTop.valuePointer=callBase+3;
    ZrCore_Value_InitAsRawObject(state,&callBase[0].value,ZR_CAST_RAW_OBJECT_AS_SUPER(callee));
    for(unsigned i=0;i<2;++i) callBase[1u+i].value=packed[i].value;
    return ZrCore_Function_PreCallPreparedResolvedVmFunctionWithArgumentSource(
            state,callBase,callee,2,1,ZR_NULL,callerFrameBase,3);
}

void setUp(void) {}
void tearDown(void) {}

int main(void) {
    SZrState *state=ZrTests_Runtime_State_Create(ZR_NULL);
    SZrFunction *caller,*callee,*pairCallee;
    SZrCallInfo *previous,*call;
    SZrProfileRuntime profile={0};
    SZrProfileRuntime *oldProfile;
    TZrStackValuePointer callerFunctionBase,callerFrameBase,callBase;
    SZrStackFramePlace sourcePlace,destinationPlace;
    REQUIRE(state != ZR_NULL);
    caller=ZrCore_Function_New(state);callee=ZrCore_Function_New(state);
    REQUIRE(caller != ZR_NULL && callee != ZR_NULL);
    REQUIRE(layout(state,caller,6,0) && layout(state,callee,2,1));
    pairCallee=ZrCore_Function_New(state);
    REQUIRE(pairCallee != ZR_NULL && layout(state,pairCallee,3,2));
    callerFunctionBase=ZrCore_Function_CheckStackAndGc(state,40,state->stackTop.valuePointer);
    REQUIRE(callerFunctionBase != ZR_NULL);
    callerFrameBase=callerFunctionBase+1;
    callBase=callerFrameBase+12;
    for(unsigned i=0;i<20;++i) ZrCore_Value_ResetAsNull(&callerFunctionBase[i].value);
    ZrCore_Value_InitAsRawObject(state,&callerFunctionBase[0].value,ZR_CAST_RAW_OBJECT_AS_SUPER(caller));
    ZrCore_Value_InitAsRawObject(state,&callBase[0].value,ZR_CAST_RAW_OBJECT_AS_SUPER(callee));
    REQUIRE(ZrCore_Function_MakeFrameSlotPlace(state,caller,callerFrameBase,3,&sourcePlace));
    REQUIRE(ZrCore_Function_MakeFrameSlotPlace(state,callee,callBase+1,0,&destinationPlace));
    REQUIRE(sourcePlace.address != destinationPlace.address);
    ZrCore_Value_InitAsInt(state,sourcePlace.address,137);
    ZrCore_Value_ResetAsNull(&callerFrameBase[3].value);
    previous=&state->baseCallInfo;
    previous->functionBase.valuePointer=callerFunctionBase;
    previous->functionTop.valuePointer=callerFrameBase+12;
    previous->metadataFunction=caller;
    previous->previous=ZR_NULL;
    previous->callStatus=ZR_CALL_STATUS_NONE;
    state->callInfoList=previous;
    state->stackTop.valuePointer=callBase+2;
    state->debugHookSignal=0;
    oldProfile=state->global->profileRuntime;
    state->global->profileRuntime=&profile;
    profile.recordHelpers=ZR_TRUE;
    ZrCore_Profile_SetCurrentState(state);
    call=ZrCore_Function_PreCallKnownVmValueWithArgumentSource(state,callBase,
            &callBase[0].value,1,ZR_NULL,callerFrameBase,3);
    REQUIRE(call != ZR_NULL && call->previous == previous);
    REQUIRE(call->hasArgumentSourceFrame && call->argumentSourceStartSlot == 3);
    REQUIRE(profile.helperCounts[ZR_PROFILE_HELPER_FRAME_VALUE_PARAMETER_COPY_DIRECT] == 1);
    REQUIRE(profile.helperCounts[ZR_PROFILE_HELPER_FRAME_VALUE_PARAMETER_COPY_CHECKED] == 0);
    REQUIRE(((SZrTypeValue *)destinationPlace.address)->type == ZR_VALUE_TYPE_INT64);
    REQUIRE(((SZrTypeValue *)destinationPlace.address)->value.nativeObject.nativeInt64 == 137);
    REQUIRE(call->functionBase.valuePointer[1].value.type == ZR_VALUE_TYPE_INT64);
    REQUIRE(call->functionBase.valuePointer[1].value.value.nativeObject.nativeInt64 == 137);
    /* A prepared window can contain a stale scalar; FromFrame remains the
     * authoritative source in that case, even for packed scalar callees. */
    state->callInfoList=previous;
    state->stackTop.valuePointer=callBase+2;
    ZrCore_Value_InitAsInt(state,&callBase[1].value,999);
    call=ZrCore_Function_PreCallPreparedResolvedVmFunctionWithArgumentSource(
            state,callBase,callee,1,1,ZR_NULL,callerFrameBase,3);
    REQUIRE(call != ZR_NULL);
    REQUIRE(((SZrTypeValue *)destinationPlace.address)->value.nativeObject.nativeInt64 == 137);
    REQUIRE(call->functionBase.valuePointer[1].value.value.nativeObject.nativeInt64 == 137);
    /* Reusing a result slot for null leaves the old scalar in the dense mirror. */
    state->callInfoList = previous;
    state->stackTop.valuePointer = callBase + 2;
    ZrCore_Value_ResetAsNull(sourcePlace.address);
    ZrCore_Value_InitAsInt(state, &callerFrameBase[3].value, 137);
    ZrCore_Value_ResetAsNull(&callBase[1].value);
    call = ZrCore_Function_PreCallKnownVmValueWithArgumentSource(state, callBase,
            &callBase[0].value, 1, ZR_NULL, callerFrameBase, 3);
    REQUIRE(call != ZR_NULL && call->hasArgumentSourceFrame);
    REQUIRE(((SZrTypeValue *)destinationPlace.address)->type == ZR_VALUE_TYPE_NULL);
    REQUIRE(callBase[1].value.type == ZR_VALUE_TYPE_NULL);
    /* Both generated entry paths can supply the argument only in the dense slot. */
    const EZrCallStatus generatedCallers[] = {
        ZR_CALL_STATUS_NATIVE_CALL | ZR_CALL_STATUS_GENERATED_FRAME_LAYOUT,
        ZR_CALL_STATUS_GENERATED_FRAME_LAYOUT,
    };
    for (unsigned i = 0; i < sizeof(generatedCallers) / sizeof(generatedCallers[0]); ++i) {
        state->callInfoList = previous;
        state->stackTop.valuePointer = callBase + 2;
        previous->callStatus = generatedCallers[i];
        ZrCore_Value_ResetAsNull(&callBase[1].value);
        ZrCore_Value_ResetAsNull(destinationPlace.address);
        call = ZrCore_Function_PreCallKnownVmValueWithArgumentSource(state, callBase,
                &callBase[0].value, 1, ZR_NULL, callerFrameBase, 3);
        REQUIRE(call != ZR_NULL && call->hasArgumentSourceFrame);
        REQUIRE(((SZrTypeValue *)destinationPlace.address)->type == ZR_VALUE_TYPE_INT64);
        REQUIRE(((SZrTypeValue *)destinationPlace.address)->value.nativeObject.nativeInt64 == 137);
        REQUIRE(callBase[1].value.type == ZR_VALUE_TYPE_INT64);
        REQUIRE(callBase[1].value.value.nativeObject.nativeInt64 == 137);
    }
    previous->callStatus = ZR_CALL_STATUS_NONE;
    /* An ordinary receiver is already rooted by the source frame. Reusing
     * the exact entry must preserve both mirrors without generic staging. */
    SZrObject *receiver = ZrCore_Object_New(state, ZR_NULL);
    REQUIRE(receiver != ZR_NULL);
    ZrCore_Object_Init(state, receiver);
    ZrCore_Value_InitAsRawObject(state, sourcePlace.address, ZR_CAST_RAW_OBJECT_AS_SUPER(receiver));
    state->callInfoList = previous;
    state->stackTop.valuePointer = callBase + 2;
    callBase[1].value = *(SZrTypeValue *)sourcePlace.address;
    call = ZrCore_Function_PreCallPreparedResolvedVmFunctionWithArgumentSource(
            state, callBase, callee, 1, 1, ZR_NULL, callerFrameBase, 3);
    REQUIRE(call != ZR_NULL && !call->hasArgumentSourceFrame);
    REQUIRE(((SZrTypeValue *)destinationPlace.address)->value.object == ZR_CAST_RAW_OBJECT_AS_SUPER(receiver));
    REQUIRE(callBase[1].value.value.object == ZR_CAST_RAW_OBJECT_AS_SUPER(receiver));
    /* Later arguments that copy bit for bit take the same entry. The callee
     * frame then holds the reference twice and null in its local slot. */
    SZrTypeValue *second = &callerFrameBase[caller->stackSize + 4u].value;
    TZrStackValuePointer calleePacked = callBase + 1 + pairCallee->stackSize;
    SZrString *text = ZR_STRING_LITERAL(state, "argument");
    REQUIRE(text != ZR_NULL);
    ZrCore_Value_InitAsRawObject(state, second, ZR_CAST_RAW_OBJECT_AS_SUPER(text));
    SZrRawObject *references[] = {ZR_CAST_RAW_OBJECT_AS_SUPER(text), ZR_CAST_RAW_OBJECT_AS_SUPER(receiver)};
    /* Without helper counting the entry stores plain arguments directly. */
    for (unsigned round = 0; round < 4; ++round) {
        unsigned i = round % 2u;
        state->global->profileRuntime = round < 2u ? &profile : ZR_NULL;
        ZrCore_Profile_SetCurrentState(state);
        ZrCore_Value_InitAsRawObject(state, second, references[i]);
        ZrCore_Value_ResetAsNull(&callerFrameBase[4].value);
        for (unsigned slot = 0; slot < 6; ++slot) ZrCore_Value_InitAsInt(state, &callBase[1u + slot].value, 7);
        call = enter_pair(state, previous, caller, pairCallee, callerFrameBase, callBase);
        REQUIRE(call != ZR_NULL && !call->hasArgumentSourceFrame);
        REQUIRE(calleePacked[0].value.value.object == ZR_CAST_RAW_OBJECT_AS_SUPER(receiver));
        REQUIRE(calleePacked[1].value.type == second->type && calleePacked[1].value.value.object == references[i]);
        REQUIRE(callBase[2].value.type == second->type && callBase[2].value.value.object == references[i]);
        REQUIRE(callBase[3].value.type == ZR_VALUE_TYPE_NULL && calleePacked[2].value.type == ZR_VALUE_TYPE_NULL);
    }
    /* Copying a struct object can clone it, so it keeps the checked entry. */
    SZrObject *structure = ZrCore_Object_NewCustomized(state, sizeof(SZrObject), ZR_OBJECT_INTERNAL_TYPE_STRUCT);
    REQUIRE(structure != ZR_NULL);
    ZrCore_Object_Init(state, structure);
    ZrCore_Value_InitAsRawObject(state, second, ZR_CAST_RAW_OBJECT_AS_SUPER(structure));
    call = enter_pair(state, previous, caller, pairCallee, callerFrameBase, callBase);
    REQUIRE(call != ZR_NULL && call->hasArgumentSourceFrame);
    /* As a receiver it takes the direct entry, but still through a value copy. */
    SZrTypeValue copied;
    ZrCore_Value_ResetAsNull(&copied);
    ZrCore_Value_InitAsRawObject(state, sourcePlace.address, ZR_CAST_RAW_OBJECT_AS_SUPER(structure));
    ZrCore_Value_Copy(state, &copied, sourcePlace.address);
    ZrCore_Value_InitAsInt(state, second, 21);
    call = enter_pair(state, previous, caller, pairCallee, callerFrameBase, callBase);
    REQUIRE(call != ZR_NULL && !call->hasArgumentSourceFrame);
    REQUIRE(calleePacked[0].value.type == copied.type);
    REQUIRE(copied.type != ZR_VALUE_TYPE_NULL || calleePacked[0].value.value.object == ZR_NULL);
    REQUIRE(calleePacked[1].value.type == ZR_VALUE_TYPE_INT64);
    REQUIRE(calleePacked[1].value.value.nativeObject.nativeInt64 == 21);
    ZrCore_Value_InitAsRawObject(state, sourcePlace.address, ZR_CAST_RAW_OBJECT_AS_SUPER(receiver));
    /* An owner left in the dense caller slot is still released on entry. */
    SZrTypeValue plain;
    ZrCore_Value_InitAsRawObject(state, &plain, ZR_CAST_RAW_OBJECT_AS_SUPER(receiver));
    ZrCore_Value_InitAsRawObject(state, second, ZR_CAST_RAW_OBJECT_AS_SUPER(text));
    ZrCore_Value_ResetAsNull(&callerFrameBase[4].value);
    REQUIRE(ZrCore_Ownership_SharePlainValue(state, &callerFrameBase[4].value, &plain));
    REQUIRE(callerFrameBase[4].value.ownershipKind == ZR_OWNERSHIP_VALUE_KIND_SHARED);
    call = enter_pair(state, previous, caller, pairCallee, callerFrameBase, callBase);
    REQUIRE(call != ZR_NULL && call->hasArgumentSourceFrame);
    REQUIRE(calleePacked[1].value.value.object == ZR_CAST_RAW_OBJECT_AS_SUPER(text));
    REQUIRE(callerFrameBase[4].value.ownershipKind == ZR_OWNERSHIP_VALUE_KIND_NONE);
    state->global->profileRuntime=oldProfile;
    ZrCore_Profile_SetCurrentState(state);
    ZrTests_Runtime_State_Destroy(state);
    puts("PASS: actual allVALUE VM PreCall consumed packed-only scalar through FromFrame");
    return 0;
}
