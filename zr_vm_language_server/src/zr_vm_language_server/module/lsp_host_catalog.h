#ifndef ZR_LSP_HOST_CATALOG_H
#define ZR_LSP_HOST_CATALOG_H
#include "zr_vm_library/native_registry.h"
typedef struct ZrLspHostCatalog ZrLspHostCatalog;
#define ZR_LSP_HOST_CATALOG_ORIGIN_PREFIX "zr-host-catalog:/"
const char *ZrLspHostCatalog_Origin(const ZrLspHostCatalog *catalog);
ZrLspHostCatalog *ZrLspHostCatalog_Open(const char *projectRoot);
/* Takes ownership of a malloc'd, NUL-terminated interface description. */
ZrLspHostCatalog *ZrLspHostCatalog_Parse(char *bytes);
/* Returns whether the content changed. Descriptors borrowed before that are then invalid. */
int ZrLspHostCatalog_Refresh(ZrLspHostCatalog **slot, const char *root, const char *changedRoot);
void ZrLspHostCatalog_Free(ZrLspHostCatalog *catalog);
/* Borrowed until refresh. The synthetic root is omitted for an empty publication. */
const ZrLibModuleDescriptor *ZrLspHostCatalog_At(const ZrLspHostCatalog *catalog, TZrSize index);
const ZrLibModuleDescriptor *ZrLspHostCatalog_Find(const ZrLspHostCatalog *catalog, const char *module);
/* All modules, for ZrLibrary_NativeRegistry_SetContractModules. */
ZrLibContractModules ZrLspHostCatalog_Modules(const ZrLspHostCatalog *catalog);
#endif
