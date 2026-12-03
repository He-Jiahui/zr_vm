/* Adapter functions consume one iterator. Cursor fields keep upstream objects and closures alive. */
enum { AD_MAP, AD_FILTER, AD_TAKE, AD_COLLECT, AD_STEP };
typedef struct {
    ZrLibCallContext *c;
    SZrTypeValue *out;
    int op;
    ZrLibTempValueRoot cursor, item, product;
    TZrBool ok;
} AdCall;
static SZrObject *ad_obj(ZrLibTempValueRoot *root) {
    return (SZrObject *) ZrCore_Value_GetRawObject(ZrLib_TempValueRoot_Value(root));
}
static SZrObject *ad_self(AdCall *a) {
    SZrTypeValue *self = ZrLib_CallContext_Self(a->c);
    return self && self->type == ZR_VALUE_TYPE_OBJECT ? (SZrObject *) self->value.object : NULL;
}
static TZrBool ad_store(ZrLibTempValueRoot *root, const SZrTypeValue *v) {
    return v && ZrLib_TempValueRoot_SetValue(root, v);
}
static void ad_run(SZrState *state, TZrPtr data) {
    AdCall *a = data;
    SZrTypeValue value;
    ZrLib_Value_SetNull(&value);
    if (!ZrLib_TempValueRoot_Begin(state, &a->cursor) || !ZrLib_TempValueRoot_Begin(state, &a->item) ||
        !ZrLib_TempValueRoot_Begin(state, &a->product))
        ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_MEMORY_ERROR);
    int op = a->op;
    TZrInt64 left = 0;
    if (op == AD_STEP) {
        SZrObject *self = ad_self(a);
        if (!self)
            return;
        const SZrTypeValue *mode = ZrLib_Object_GetFieldCString(state, self, "__op");
        if (!mode || !ZR_VALUE_IS_TYPE_SIGNED_INT(mode->type))
            return;
        op = (int) mode->value.nativeObject.nativeInt64;
        if (op < AD_MAP || op > AD_TAKE)
            return;
        if (op == AD_TAKE) {
            const SZrTypeValue *n = ZrLib_Object_GetFieldCString(state, ad_self(a), "__left");
            if (!n || !ZR_VALUE_IS_TYPE_SIGNED_INT(n->type))
                return;
            left = n->value.nativeObject.nativeInt64;
        }
        if (!ad_store(&a->cursor, ZrLib_Object_GetFieldCString(state, ad_self(a), "__source")))
            return;
    } else {
        SZrTypeValue *input = ZrLib_CallContext_Argument(a->c, 0);
        if (!input)
            return;
        if (!ZrCore_Object_IterInit(state, input, &value)) {
            if (state->threadStatus != ZR_THREAD_STATUS_FINE)
                return;
            input = ZrLib_CallContext_Argument(a->c, 0);
            if (!input || input->type != ZR_VALUE_TYPE_OBJECT)
                return;
            value = *input;
        }
        if (!ad_store(&a->cursor, &value))
            return;
        if (op != AD_COLLECT) {
            SZrObject *adapter = ZrLib_Type_NewInstance(state, "zr.iteration.AdapterCursor");
            if (!adapter || !ZrLib_TempValueRoot_SetObject(&a->product, adapter, ZR_VALUE_TYPE_OBJECT))
                return;
            ZrLib_Object_SetFieldCString(state, ad_obj(&a->product), "__source", ZrLib_TempValueRoot_Value(&a->cursor));
            ZrLib_Value_SetInt(state, &value, op);
            ZrLib_Object_SetFieldCString(state, ad_obj(&a->product), "__op", &value);
            if (op == AD_TAKE) {
                if (!ZrLib_CallContext_ReadInt(a->c, 1, &left))
                    return;
                if (left < 0)
                    ZrCore_Debug_RunError(state, "take requires a nonnegative limit");
                ZrLib_Value_SetInt(state, &value, left);
                ZrLib_Object_SetFieldCString(state, ad_obj(&a->product), "__left", &value);
            } else {
                SZrTypeValue *callable = NULL;
                if (!ZrLib_CallContext_ReadFunction(a->c, 1, &callable))
                    return;
                ZrLib_Object_SetFieldCString(state, ad_obj(&a->product), "__fn", callable);
            }
            *a->out = *ZrLib_TempValueRoot_Value(&a->product);
            a->ok = ZR_TRUE;
            return;
        }
        SZrObject *result = ZrLib_Array_New(state);
        if (!result || !ZrLib_TempValueRoot_SetObject(&a->product, result, ZR_VALUE_TYPE_ARRAY))
            return;
    }
    while (op != AD_TAKE || left > 0) {
        if (!ZrCore_Object_IterMoveNext(state, ZrLib_TempValueRoot_Value(&a->cursor), &value) ||
            value.type != ZR_VALUE_TYPE_BOOL)
            return;
        if (!value.value.nativeObject.nativeBool)
            break;
        if (!ZrCore_Object_IterCurrent(state, ZrLib_TempValueRoot_Value(&a->cursor), &value) ||
            !ad_store(&a->item, &value))
            return;
        if (op == AD_COLLECT) {
            if (!ZrLib_Array_PushValue(state, ad_obj(&a->product), ZrLib_TempValueRoot_Value(&a->item)))
                return;
            continue;
        }
        if (op == AD_MAP || op == AD_FILTER) {
            const SZrTypeValue *fn = ZrLib_Object_GetFieldCString(state, ad_self(a), "__fn");
            if (!fn || !ZrLib_CallValue(state, fn, NULL, ZrLib_TempValueRoot_Value(&a->item), 1, &value))
                return;
            if (op == AD_FILTER) {
                if (value.type != ZR_VALUE_TYPE_BOOL)
                    ZrCore_Debug_RunError(state, "filter predicate must return bool");
                if (!value.value.nativeObject.nativeBool)
                    continue;
            } else if (!ad_store(&a->item, &value))
                return;
        }
        if (op == AD_TAKE) {
            ZrLib_Value_SetInt(state, &value, left - 1);
            ZrLib_Object_SetFieldCString(state, ad_self(a), "__left", &value);
        }
        ZrLib_Object_SetFieldCString(state, ad_self(a), "current", ZrLib_TempValueRoot_Value(&a->item));
        ZrLib_Value_SetBool(state, a->out, ZR_TRUE);
        a->ok = ZR_TRUE;
        return;
    }
    if (op == AD_COLLECT)
        *a->out = *ZrLib_TempValueRoot_Value(&a->product);
    else {
        ZrLib_Value_SetNull(&value);
        ZrLib_Object_SetFieldCString(state, ad_self(a), "current", &value);
        ZrLib_Value_SetBool(state, a->out, ZR_FALSE);
    }
    a->ok = ZR_TRUE;
}
static TZrBool ad_apply(ZrLibCallContext *c, SZrTypeValue *v, int op) {
    AdCall a = {.c = c, .out = v, .op = op};
    EZrThreadStatus status = ZrCore_Exception_TryRun(c->state, ad_run, &a);
    ZrLib_TempValueRoot_End(&a.product);
    ZrLib_TempValueRoot_End(&a.item);
    ZrLib_TempValueRoot_End(&a.cursor);
    if (status != ZR_THREAD_STATUS_FINE)
        ZrCore_Exception_Throw(c->state, status);
    return a.ok;
}
#define AD_OP(name, mode)                                                                                              \
    static TZrBool name(ZrLibCallContext *c, SZrTypeValue *v) { return ad_apply(c, v, mode); }
AD_OP(ad_map, AD_MAP)
AD_OP(ad_filter, AD_FILTER) AD_OP(ad_take, AD_TAKE) AD_OP(ad_collect, AD_COLLECT) AD_OP(ad_step, AD_STEP) static TZrBool
        ad_identity(ZrLibCallContext *c, SZrTypeValue *v) {
    SZrTypeValue *self = ZrLib_CallContext_Self(c);
    if (!self)
        return ZR_FALSE;
    *v = *self;
    return ZR_TRUE;
}
static const ZrLibParameterDescriptor ad_args[] = {{"source", "object", NULL, 0}, {"callback", "function", NULL, 0}};
static const ZrLibParameterDescriptor ad_limit[] = {{"source", "object", NULL, 0}, {"limit", "int", NULL, 0}};
static const ZrLibFunctionDescriptor ad_functions[] = {
        {"map", 2, 2, ad_map, "AdapterCursor", "Lazy projection of a single-pass cursor.", ad_args, 2},
        {"filter", 2, 2, ad_filter, "AdapterCursor", "Lazy boolean filter.", ad_args, 2},
        {"take", 2, 2, ad_take, "AdapterCursor", "Consume at most limit values.", ad_limit, 2},
        {"collect", 1, 1, ad_collect, "object[]", "Consume the iterator into an array.", ad_args, 1}};
static const ZrLibFieldDescriptor ad_fields[] = {ZR_LIB_FIELD_DESCRIPTOR_ROLE_INIT(
        "current", "object", "Last element read.", ZR_MEMBER_CONTRACT_ROLE_ITERATOR_CURRENT_FIELD)};
static const ZrLibMethodDescriptor ad_methods[] = {
        ZR_LIB_METHOD_DESCRIPTOR_ROLE_INIT("getIterator", 0, 0, ad_identity, "AdapterCursor",
                                           "Return this single-pass cursor.", ZR_FALSE, NULL, 0,
                                           ZR_MEMBER_CONTRACT_ROLE_ITERABLE_INIT),
        ZR_LIB_METHOD_DESCRIPTOR_ROLE_INIT("moveNext", 0, 0, ad_step, "bool", "Advance the upstream source.", ZR_FALSE,
                                           NULL, 0, ZR_MEMBER_CONTRACT_ROLE_ITERATOR_MOVE_NEXT)};
