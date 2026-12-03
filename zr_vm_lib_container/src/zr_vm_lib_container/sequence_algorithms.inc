/* Shares the live Array/Span indexing and comparison implementations above. */
typedef struct {
    ZrLibCallContext *call;
    TZrBool span, ok;
    size_t *order, *scratch;
    ZrLibTempValueRoot values, item;
} ZrSequenceSort;

static SZrObject *sort_values(ZrSequenceSort *s) {
    return (SZrObject *) ZrCore_Value_GetRawObject(ZrLib_TempValueRoot_Value(&s->values));
}
static TZrBool sort_element(ZrSequenceSort *s, size_t index, const SZrTypeValue *value, SZrTypeValue *out) {
    ZrLibCallContext op = {0};
    SZrTypeValue args[2];
    op.state = s->call->state;
    op.selfValue = ZrLib_CallContext_Self(s->call);
    op.argumentValues = args;
    op.argumentCount = value ? 2 : 1;
    ZrLib_Value_SetInt(op.state, &args[0], (TZrInt64) index);
    if (value) {
        args[1] = *value;
        return s->span ? ZrVmLibContainer_ContiguousView_SetItem(&op, out) : zr_container_array_set_item(&op, out);
    }
    return s->span ? ZrVmLibContainer_ContiguousView_GetItem(&op, out) : zr_container_array_get_item(&op, out);
}
static TZrInt64 sort_compare(ZrSequenceSort *s, size_t a, size_t b) {
    SZrState *state = s->call->state;
    SZrTypeValue pair[2];
    const SZrTypeValue *left = ZrLib_Array_Get(state, sort_values(s), a),
                       *right = ZrLib_Array_Get(state, sort_values(s), b);
    if (!left || !right)
        ZrCore_Debug_RunError(state, "sort lost its value snapshot");
    pair[0] = *left;
    pair[1] = *right;
    if (!s->call->argumentCount)
        return zr_container_values_compare(state, &pair[0], &pair[1]);
    SZrTypeValue *comparer = ZrLib_CallContext_Argument(s->call, 0), comparison;
    if (!comparer || comparer->type != ZR_VALUE_TYPE_OBJECT || !comparer->value.object ||
        !zr_container_call_method(state, (SZrObject *) comparer->value.object, "compare", pair, 2, &comparison) ||
        !ZR_VALUE_IS_TYPE_SIGNED_INT(comparison.type))
        ZrCore_Debug_RunError(state, "sort requires comparer.compare(left, right): int");
    return comparison.value.nativeObject.nativeInt64;
}
static void sequence_sort_run(SZrState *state, TZrPtr data) {
    ZrSequenceSort *s = data;
    SZrObject *self = zr_container_self_object(s->call);
    TZrInt64 length = self ? zr_container_get_int_field(state, self, kContainerLengthField, -1) : -1;
    if (length < 0 || (TZrUInt64) length > SIZE_MAX / sizeof(size_t))
        return;
    size_t n = (size_t) length;
    if (n < 2) {
        s->ok = ZR_TRUE;
        return;
    }
    s->order = malloc(n * sizeof(*s->order));
    s->scratch = malloc(n * sizeof(*s->scratch));
    if (!s->order || !s->scratch || !ZrLib_TempValueRoot_Begin(state, &s->values) ||
        !ZrLib_TempValueRoot_Begin(state, &s->item))
        ZrCore_Exception_Throw(state, ZR_THREAD_STATUS_MEMORY_ERROR);
    SZrObject *values = ZrLib_Array_New(state);
    if (!values || !ZrLib_TempValueRoot_SetObject(&s->values, values, ZR_VALUE_TYPE_ARRAY))
        return;
    for (size_t i = 0; i < n; ++i) {
        SZrTypeValue v;
        ZrLib_Value_SetNull(&v);
        s->order[i] = i;
        if (!sort_element(s, i, NULL, &v) || !ZrLib_TempValueRoot_SetValue(&s->item, &v) ||
            !ZrLib_Array_PushValue(state, sort_values(s), ZrLib_TempValueRoot_Value(&s->item)))
            return;
    }
    for (size_t width = 1; width < n; width *= 2) {
        for (size_t start = 0; start < n; start += width * 2) {
            size_t mid = start + width < n ? start + width : n, end = mid + width < n ? mid + width : n;
            size_t a = start, b = mid;
            for (size_t k = start; k < end; ++k)
                s->scratch[k] = (a < mid && (b == end || sort_compare(s, s->order[a], s->order[b]) <= 0))
                                        ? s->order[a++]
                                        : s->order[b++];
        }
        size_t *tmp = s->order;
        s->order = s->scratch;
        s->scratch = tmp;
    }
    self = zr_container_self_object(s->call);
    if (!self || zr_container_get_int_field(state, self, kContainerLengthField, -1) != length)
        ZrCore_Debug_RunError(state, "collection resized by sort comparer");
    for (size_t i = 0; i < n; ++i) {
        SZrTypeValue ignored;
        ZrLib_Value_SetNull(&ignored);
        const SZrTypeValue *next = ZrLib_Array_Get(state, sort_values(s), s->order[i]);
        if (!next || !sort_element(s, i, next, &ignored))
            return;
    }
    s->ok = ZR_TRUE;
}
static TZrBool sequence_sort(ZrLibCallContext *c, SZrTypeValue *r, TZrBool span) {
    ZrSequenceSort s = {.call = c, .span = span};
    EZrThreadStatus status = ZrCore_Exception_TryRun(c->state, sequence_sort_run, &s);
    ZrLib_TempValueRoot_End(&s.item);
    ZrLib_TempValueRoot_End(&s.values);
    free(s.scratch);
    free(s.order);
    if (status != ZR_THREAD_STATUS_FINE)
        ZrCore_Exception_Throw(c->state, status);
    ZrLib_Value_SetNull(r);
    return s.ok;
}
static TZrBool array_sort(ZrLibCallContext *c, SZrTypeValue *r) { return sequence_sort(c, r, ZR_FALSE); }
static TZrBool span_sort(ZrLibCallContext *c, SZrTypeValue *r) { return sequence_sort(c, r, ZR_TRUE); }

static TZrBool seq_enqueue(ZrLibCallContext *c, SZrTypeValue *r) {
    SZrTypeValue node;
    ZrLib_Value_SetNull(&node);
    TZrBool success = zr_container_linked_list_add_last(c, &node);
    ZrLib_Value_SetNull(r);
    return success;
}
static TZrBool priority_enqueue(ZrLibCallContext *c, SZrTypeValue *r) {
    TZrInt64 priority;
    SZrTypeValue node;
    ZrLib_Value_SetNull(&node);
    if (!ZrLib_CallContext_ReadInt(c, 1, &priority) || !zr_container_linked_list_add_last(c, &node))
        return ZR_FALSE;
    SZrObject *added = (SZrObject *) node.value.object;
    if (!zr_container_set_int_field_fast(c->state, added, "__zr_priority", priority)) {
        zr_container_linked_list_unlink_node(c->state, zr_container_self_object(c), added);
        return ZR_FALSE;
    }
    ZrLib_Value_SetNull(r);
    return ZR_TRUE;
}
static TZrBool priority_dequeue(ZrLibCallContext *c, SZrTypeValue *r) {
    SZrObject *self = zr_container_self_object(c), *best = NULL;
    if (!self)
        return ZR_FALSE;
    TZrInt64 min = 0, remaining = zr_container_get_int_field(c->state, self, kContainerCountField, 0);
    for (SZrObject *node = zr_container_get_object_field_fast(c->state, self, kContainerFirstField);
         node && remaining-- > 0; node = zr_container_get_object_field_fast(c->state, node, kContainerNextField)) {
        TZrInt64 v = zr_container_get_int_field(c->state, node, "__zr_priority", 0);
        if (!best || v < min) {
            best = node;
            min = v;
        }
    }
    if (!best) {
        ZrLib_Value_SetNull(r);
        return ZR_TRUE;
    }
    if (!zr_container_result_copy_no_profile(
                c->state, r, zr_container_get_own_field_value_fast(c->state, best, kContainerValueField)))
        return ZR_FALSE;
    zr_container_linked_list_unlink_node(c->state, self, best);
    return ZR_TRUE;
}
