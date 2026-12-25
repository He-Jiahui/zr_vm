//
// Interface descriptions of native modules, and their loopback publication.
//

#include "internal.h"

#include <stdlib.h>

#include "zr_vm_lib_network/interface_publisher.h"
#include "zr_vm_library/native_interface.h"

/* The handle is the network publisher itself. Only this file knows that. */
static ZrNetworkInterfacePublisher *zr_rust_binding_publisher(const ZrRustBindingInterfacePublisher *publisher) {
    return (ZrNetworkInterfacePublisher *)publisher;
}

ZrRustBindingStatus ZrRustBinding_NativeInterface_Describe(const ZrRustBindingNativeModule *const *modules,
                                                           TZrSize moduleCount,
                                                           TZrChar **outText) {
    const ZrLibModuleDescriptor **descriptors;

    if (outText == ZR_NULL || (moduleCount > 0U && modules == ZR_NULL)) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT, "modules or outText is null");
    }
    *outText = ZR_NULL;
    descriptors = (const ZrLibModuleDescriptor **)calloc(moduleCount + 1U, sizeof(*descriptors));
    if (descriptors == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INTERNAL_ERROR,
                                         "failed to allocate native interface descriptors");
    }
    for (TZrSize index = 0U; index < moduleCount; index++) {
        descriptors[index] = zr_rust_binding_native_module_descriptor(modules[index]);
    }
    *outText = ZrLibrary_NativeInterface_SerializeModules(descriptors, moduleCount);
    free((void *)descriptors);
    if (*outText == ZR_NULL) {
        return zr_rust_binding_set_error(
                ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                "native modules cannot be described: a name is missing or repeated, or the text is too large");
    }
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

void ZrRustBinding_NativeInterface_FreeText(TZrChar *text) {
    ZrLibrary_NativeInterface_FreeText(text);
}

ZrRustBindingStatus ZrRustBinding_InterfacePublisher_Start(const TZrChar *directory,
                                                           const TZrChar *text,
                                                           ZrRustBindingInterfacePublisher **outPublisher) {
    ZrNetworkInterfacePublisher *publisher = ZR_NULL;
    TZrChar error[ZR_RUST_BINDING_ERROR_MESSAGE_CAPACITY] = {0};

    if (directory == ZR_NULL || text == ZR_NULL || outPublisher == ZR_NULL) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "directory, text, or outPublisher is null");
    }
    *outPublisher = ZR_NULL;
    if (!ZrNetwork_InterfacePublisher_Start(directory, text, &publisher, error, sizeof(error))) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_IO_ERROR, "%s", error);
    }
    *outPublisher = (ZrRustBindingInterfacePublisher *)publisher;
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_InterfacePublisher_Update(ZrRustBindingInterfacePublisher *publisher,
                                                            const TZrChar *text) {
    if (!ZrNetwork_InterfacePublisher_Update(zr_rust_binding_publisher(publisher), text)) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_INVALID_ARGUMENT,
                                         "publisher is null, or the text is empty or too large");
    }
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

ZrRustBindingStatus ZrRustBinding_InterfacePublisher_GetEndpoint(const ZrRustBindingInterfacePublisher *publisher,
                                                                 TZrChar *buffer,
                                                                 TZrSize bufferSize) {
    if (!ZrNetwork_InterfacePublisher_GetEndpoint(zr_rust_binding_publisher(publisher), buffer, bufferSize)) {
        return zr_rust_binding_set_error(ZR_RUST_BINDING_STATUS_BUFFER_TOO_SMALL,
                                         "failed to copy interface publisher endpoint");
    }
    zr_rust_binding_clear_error();
    return ZR_RUST_BINDING_STATUS_OK;
}

void ZrRustBinding_InterfacePublisher_Stop(ZrRustBindingInterfacePublisher *publisher) {
    ZrNetwork_InterfacePublisher_Stop(zr_rust_binding_publisher(publisher));
}
