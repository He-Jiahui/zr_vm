//
// Loopback publication of a host's native interface description.
//

#ifndef ZR_VM_LIB_NETWORK_INTERFACE_PUBLISHER_H
#define ZR_VM_LIB_NETWORK_INTERFACE_PUBLISHER_H

#include "zr_vm_lib_network/network.h"

/* The language server looks for these files below the project directory. */
#define ZR_NETWORK_INTERFACE_DIRECTORY ".zircon/zr-language"
#define ZR_NETWORK_INTERFACE_ENDPOINT_FILE "endpoint"
#define ZR_NETWORK_INTERFACE_CATALOG_FILE "interfaces.json"
#define ZR_NETWORK_INTERFACE_REQUEST "manifest\n"

/** @brief One published description. It owns a listener, a thread and a copy of the text, never a VM. */
typedef struct ZrNetworkInterfacePublisher ZrNetworkInterfacePublisher;

/**
 * @brief Save the description in directory and serve it on a loopback port of the system's choice.
 *
 * directory is <project>/ZR_NETWORK_INTERFACE_DIRECTORY for the language server; missing parents are created.
 * text comes from ZrLibrary_NativeInterface_Serialize* and is copied.
 * @return On success the caller owns *outPublisher and releases it with Stop. On failure *outPublisher is NULL.
 */
ZR_NETWORK_API TZrBool ZrNetwork_InterfacePublisher_Start(const TZrChar *directory,
                                                          const TZrChar *text,
                                                          ZrNetworkInterfacePublisher **outPublisher,
                                                          TZrChar *errorBuffer,
                                                          TZrSize errorBufferSize);
/**
 * @brief Publish a new description. The socket serves it at once; the saved file follows on the service thread.
 * @return False leaves the previous description in place.
 */
ZR_NETWORK_API TZrBool ZrNetwork_InterfacePublisher_Update(ZrNetworkInterfacePublisher *publisher,
                                                           const TZrChar *text);
ZR_NETWORK_API TZrBool ZrNetwork_InterfacePublisher_GetEndpoint(const ZrNetworkInterfacePublisher *publisher,
                                                                TZrChar *buffer,
                                                                TZrSize bufferSize);
/**
 * @brief Stop serving and release the publisher. NULL is allowed.
 *
 * The endpoint file is removed unless another publisher replaced it. The saved description stays for offline use.
 * @pre No other thread still uses the publisher.
 */
ZR_NETWORK_API void ZrNetwork_InterfacePublisher_Stop(ZrNetworkInterfacePublisher *publisher);

#endif // ZR_VM_LIB_NETWORK_INTERFACE_PUBLISHER_H
