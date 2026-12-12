#ifndef ZR_LSP_HOST_CATALOG_H
#define ZR_LSP_HOST_CATALOG_H
#include "zr_vm_library/native_binding.h"
typedef struct ZrLspHostCatalog ZrLspHostCatalog;
#define ZR_LSP_HOST_CATALOG_ORIGIN_PREFIX "zr-host-catalog:/"
const char *ZrLspHostCatalog_Origin(const ZrLspHostCatalog *catalog);
ZrLspHostCatalog *ZrLspHostCatalog_Open(const char *projectRoot);
void ZrLspHostCatalog_Refresh(ZrLspHostCatalog **slot, const char *root, const char *changedRoot);
void ZrLspHostCatalog_Free(ZrLspHostCatalog *catalog);
/* Borrowed until refresh. The synthetic root is omitted for an empty publication. */
const ZrLibModuleDescriptor *ZrLspHostCatalog_At(const ZrLspHostCatalog *catalog, TZrSize index);
const ZrLibModuleDescriptor *ZrLspHostCatalog_Find(const ZrLspHostCatalog *catalog, const char *module);
#endif
