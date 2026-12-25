use super::{
    bridge,
    callbacks::{vm_function, Thunk, Visit, VISIT_ARGUMENT, VISIT_STRING},
    frame::{Frame, Outcome},
};
use crate::*;
use std::ffi::{c_char, c_void};

bridge! {
    ZrRustBinding_NativeModuleBuilder_New(
        moduleName: *const c_char as text,
        outBuilder: *mut *mut ZrRustBindingNativeModuleBuilder as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeModuleBuilder_SetDocumentation(
        builder: *mut ZrRustBindingNativeModuleBuilder as raw,
        documentation: *const c_char as text,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeModuleBuilder_SetModuleVersion(
        builder: *mut ZrRustBindingNativeModuleBuilder as raw,
        moduleVersion: *const c_char as text,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeModuleBuilder_SetTypeHintsJson(
        builder: *mut ZrRustBindingNativeModuleBuilder as raw,
        typeHintsJson: *const c_char as text,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeModuleBuilder_SetRuntimeRequirements(
        builder: *mut ZrRustBindingNativeModuleBuilder as raw,
        minRuntimeAbi: TZrUInt32 as raw,
        requiredCapabilities: TZrUInt64 as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeModuleBuilder_AddTypeHint(
        builder: *mut ZrRustBindingNativeModuleBuilder as raw,
        descriptor: *const ZrRustBindingNativeTypeHintDescriptor as type_hint,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeModuleBuilder_AddModuleLink(
        builder: *mut ZrRustBindingNativeModuleBuilder as raw,
        descriptor: *const ZrRustBindingNativeModuleLinkDescriptor as module_link,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeModuleBuilder_AddConstant(
        builder: *mut ZrRustBindingNativeModuleBuilder as raw,
        descriptor: *const ZrRustBindingNativeConstantDescriptor as constant,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeModuleBuilder_AddFunction(
        builder: *mut ZrRustBindingNativeModuleBuilder as raw,
        descriptor: *const ZrRustBindingNativeFunctionDescriptor as function,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeModuleBuilder_AddType(
        builder: *mut ZrRustBindingNativeModuleBuilder as raw,
        descriptor: *const ZrRustBindingNativeTypeDescriptor as native_type,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeModuleBuilder_Build(
        builder: *mut ZrRustBindingNativeModuleBuilder as raw,
        outModule: *mut *mut ZrRustBindingNativeModule as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeModuleBuilder_Free(
        builder: *mut ZrRustBindingNativeModuleBuilder as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeModule_Free(
        module: *mut ZrRustBindingNativeModule as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_Runtime_RegisterNativeModule(
        runtime: *mut ZrRustBindingRuntime as raw,
        module: *mut ZrRustBindingNativeModule as raw,
        outRegistration: *mut *mut ZrRustBindingRuntimeNativeModuleRegistration as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_RuntimeNativeModuleRegistration_Free(
        registration: *mut ZrRustBindingRuntimeNativeModuleRegistration as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeCallContext_GetModuleName(
        context: *const ZrRustBindingNativeCallContext as raw,
        buffer: *mut c_char as text_buffer [bufferSize],
        bufferSize: TZrSize as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeCallContext_GetTypeName(
        context: *const ZrRustBindingNativeCallContext as raw,
        buffer: *mut c_char as text_buffer [bufferSize],
        bufferSize: TZrSize as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeCallContext_GetCallableName(
        context: *const ZrRustBindingNativeCallContext as raw,
        buffer: *mut c_char as text_buffer [bufferSize],
        bufferSize: TZrSize as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeCallContext_GetArgumentCount(
        context: *const ZrRustBindingNativeCallContext as raw,
        outArgumentCount: *mut TZrSize as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeCallContext_SetErrorMessage(
        context: *mut ZrRustBindingNativeCallContext as raw,
        message: *const c_char as text,
    );
    ZrRustBinding_NativeCallContext_CheckArity(
        context: *const ZrRustBindingNativeCallContext as raw,
        minArgumentCount: TZrSize as raw,
        maxArgumentCount: TZrSize as raw,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeArgumentView_GetKind(
        argument: *const ZrRustBindingNativeArgumentView as raw,
        outKind: *mut ZrRustBindingValueKind as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeArgumentView_ReadBool(
        argument: *const ZrRustBindingNativeArgumentView as raw,
        outBoolValue: *mut TZrBool as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeArgumentView_ReadInt(
        argument: *const ZrRustBindingNativeArgumentView as raw,
        outIntValue: *mut TZrInt64 as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeArgumentView_ReadFloat(
        argument: *const ZrRustBindingNativeArgumentView as raw,
        outFloatValue: *mut TZrFloat64 as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeArgumentView_ByteArrayLength(
        argument: *const ZrRustBindingNativeArgumentView as raw,
        outLength: *mut TZrSize as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeArgumentView_ByteArrayGet(
        argument: *const ZrRustBindingNativeArgumentView as raw,
        index: TZrSize as raw,
        outByteValue: *mut u8 as inout,
    ) -> ZrRustBindingStatus;
    ZrRustBinding_NativeCallContext_GetSelf(
        context: *const ZrRustBindingNativeCallContext as raw,
        outSelfValue: *mut *mut ZrRustBindingValue as inout,
    ) -> ZrRustBindingStatus;
}

mod visitors {
    use super::*;

    #[link(wasm_import_module = "./zr_vm_browser.js")]
    extern "C" {
        pub fn ZrRustBinding_NativeCallContext_WithArgument(
            context: *const ZrRustBindingNativeCallContext,
            index: TZrSize,
            visitor: u32,
            visit: *const c_void,
        ) -> ZrRustBindingStatus;
        pub fn ZrRustBinding_NativeArgumentView_WithString(
            argument: *const ZrRustBindingNativeArgumentView,
            visitor: u32,
            visit: *const c_void,
        ) -> ZrRustBindingStatus;
        pub fn ZrRustBinding_NativeArgumentView_WithField(
            argument: *const ZrRustBindingNativeArgumentView,
            fieldName: u32,
            visitor: u32,
            visit: *const c_void,
        ) -> ZrRustBindingStatus;
    }
}

/// # Safety
/// The same rules as the C function of this name.
pub unsafe fn ZrRustBinding_NativeCallContext_WithArgument(
    context: *const ZrRustBindingNativeCallContext,
    index: TZrSize,
    visitor: FZrRustBindingNativeArgumentVisitor,
    userData: TZrPtr,
) -> ZrRustBindingStatus {
    let visit = Visit {
        visitor,
        user_data: userData,
    };
    visitors::ZrRustBinding_NativeCallContext_WithArgument(
        context,
        index,
        vm_function(VISIT_ARGUMENT),
        (&visit as *const Visit<_>).cast(),
    )
}

/// # Safety
/// The same rules as the C function of this name.
pub unsafe fn ZrRustBinding_NativeArgumentView_WithField(
    argument: *const ZrRustBindingNativeArgumentView,
    fieldName: *const c_char,
    visitor: FZrRustBindingNativeArgumentVisitor,
    userData: TZrPtr,
) -> ZrRustBindingStatus {
    let visit = Visit {
        visitor,
        user_data: userData,
    };
    let mut frame = Frame::new();
    let status = visitors::ZrRustBinding_NativeArgumentView_WithField(
        argument,
        frame.text(fieldName),
        vm_function(VISIT_ARGUMENT),
        (&visit as *const Visit<_>).cast(),
    );
    frame.finish(Outcome::succeeded(&status));
    status
}

/// The visitor sees a copy of the string.
///
/// # Safety
/// The same rules as the C function of this name.
pub unsafe fn ZrRustBinding_NativeArgumentView_WithString(
    argument: *const ZrRustBindingNativeArgumentView,
    visitor: FZrRustBindingNativeStringVisitor,
    userData: TZrPtr,
) -> ZrRustBindingStatus {
    let visit = Visit {
        visitor,
        user_data: userData,
    };
    visitors::ZrRustBinding_NativeArgumentView_WithString(
        argument,
        vm_function(VISIT_STRING),
        (&visit as *const Visit<_>).cast(),
    )
}

/// The fields that functions, methods and meta methods share.
macro_rules! move_callable {
    ($frame:ident, $item:ident) => {
        Thunk::install(
            $frame,
            &mut $item.callback,
            &mut $item.userData,
            &mut $item.destroyUserData,
        );
        $frame.move_text(&mut $item.returnTypeName);
        $frame.move_text(&mut $item.documentation);
        $item.parameters = $frame.parameters($item.parameters, $item.parameterCount);
        $item.genericParameters =
            $frame.generic_parameters($item.genericParameters, $item.genericParameterCount);
    };
}

impl Frame {
    unsafe fn type_hint(&mut self, hint: *const ZrRustBindingNativeTypeHintDescriptor) -> u32 {
        self.move_items(hint, 1, |frame, hint| {
            frame.move_text(&mut hint.symbolName);
            frame.move_text(&mut hint.symbolKind);
            frame.move_text(&mut hint.signature);
            frame.move_text(&mut hint.documentation);
        }) as u32
    }

    unsafe fn module_link(&mut self, link: *const ZrRustBindingNativeModuleLinkDescriptor) -> u32 {
        self.move_items(link, 1, |frame, link| {
            frame.move_text(&mut link.name);
            frame.move_text(&mut link.moduleName);
            frame.move_text(&mut link.documentation);
        }) as u32
    }

    unsafe fn constant(&mut self, constant: *const ZrRustBindingNativeConstantDescriptor) -> u32 {
        self.move_items(constant, 1, |frame, constant| {
            frame.move_text(&mut constant.name);
            frame.move_text(&mut constant.stringValue);
            frame.move_text(&mut constant.documentation);
            frame.move_text(&mut constant.typeName);
        }) as u32
    }

    unsafe fn parameters(
        &mut self,
        parameters: *const ZrRustBindingNativeParameterDescriptor,
        count: usize,
    ) -> *const ZrRustBindingNativeParameterDescriptor {
        self.move_items(parameters, count, |frame, parameter| {
            frame.move_text(&mut parameter.name);
            frame.move_text(&mut parameter.typeName);
            frame.move_text(&mut parameter.documentation);
        })
    }

    unsafe fn generic_parameters(
        &mut self,
        parameters: *const ZrRustBindingNativeGenericParameterDescriptor,
        count: usize,
    ) -> *const ZrRustBindingNativeGenericParameterDescriptor {
        self.move_items(parameters, count, |frame, parameter| {
            frame.move_text(&mut parameter.name);
            frame.move_text(&mut parameter.documentation);
            frame.move_texts(
                &mut parameter.constraintTypeNames,
                parameter.constraintTypeCount,
            );
        })
    }

    unsafe fn function(&mut self, function: *const ZrRustBindingNativeFunctionDescriptor) -> u32 {
        self.move_items(function, 1, |frame, function| {
            frame.move_text(&mut function.name);
            move_callable!(frame, function);
        }) as u32
    }

    unsafe fn native_type(&mut self, native_type: *const ZrRustBindingNativeTypeDescriptor) -> u32 {
        self.move_items(native_type, 1, |frame, item| {
            item.fields = frame.move_items(item.fields, item.fieldCount, |frame, field| {
                frame.move_text(&mut field.name);
                frame.move_text(&mut field.typeName);
                frame.move_text(&mut field.documentation);
            });
            item.methods = frame.move_items(item.methods, item.methodCount, |frame, method| {
                frame.move_text(&mut method.name);
                move_callable!(frame, method);
            });
            item.metaMethods =
                frame.move_items(item.metaMethods, item.metaMethodCount, |frame, method| {
                    move_callable!(frame, method);
                });
            item.enumMembers =
                frame.move_items(item.enumMembers, item.enumMemberCount, |frame, member| {
                    frame.move_text(&mut member.name);
                    frame.move_text(&mut member.stringValue);
                    frame.move_text(&mut member.documentation);
                });
            item.genericParameters =
                frame.generic_parameters(item.genericParameters, item.genericParameterCount);
            frame.move_texts(&mut item.implementsTypeNames, item.implementsTypeCount);
            for text in [
                &mut item.name,
                &mut item.documentation,
                &mut item.extendsTypeName,
                &mut item.enumValueTypeName,
                &mut item.constructorSignature,
                &mut item.ffiLoweringKind,
                &mut item.ffiViewTypeName,
                &mut item.ffiUnderlyingTypeName,
                &mut item.ffiOwnerMode,
                &mut item.ffiReleaseHook,
            ] {
                frame.move_text(text);
            }
        }) as u32
    }
}
