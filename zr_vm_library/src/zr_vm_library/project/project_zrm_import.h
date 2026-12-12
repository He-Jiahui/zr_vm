#ifndef ZR_PROJECT_ZRM_IMPORT_H
#define ZR_PROJECT_ZRM_IMPORT_H

#include "zr_vm_library/project.h"

TZrBool library_project_resolve_zrm_module_entry(const SZrLibrary_Project *project, const TZrChar *moduleName,
        const SZrLibrary_ZrmArchive **outArchive, const SZrLibrary_ZrmEntryInfo **outEntry, TZrSize *outPackageIndex);
SZrString *library_project_resolve_zrm_import(SZrState *state, TZrSize index, SZrString *key);

#endif
