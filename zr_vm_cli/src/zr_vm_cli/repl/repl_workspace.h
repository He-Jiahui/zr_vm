#ifndef ZR_VM_CLI_REPL_WORKSPACE_H
#define ZR_VM_CLI_REPL_WORKSPACE_H

#include "zr_vm_common.h"

typedef struct ZrCliReplWorkspace {
    TZrChar root[4096];
    TZrChar project[4096];
    TZrChar **files;
    TZrSize fileCount;
    TZrSize fileCapacity;
    TZrSize selected;
} ZrCliReplWorkspace;

void ZrCli_ReplWorkspace_Init(ZrCliReplWorkspace *workspace);
void ZrCli_ReplWorkspace_Free(ZrCliReplWorkspace *workspace);
TZrBool ZrCli_ReplWorkspace_Open(ZrCliReplWorkspace *workspace, const TZrChar *path);
TZrBool ZrCli_ReplWorkspace_Refresh(ZrCliReplWorkspace *workspace);
const TZrChar *ZrCli_ReplWorkspace_SelectedPath(const ZrCliReplWorkspace *workspace);
void ZrCli_ReplWorkspace_Move(ZrCliReplWorkspace *workspace, TZrInt32 delta);
void ZrCli_ReplWorkspace_WriteSummary(const ZrCliReplWorkspace *workspace);

#endif
