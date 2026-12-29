#include "repl/repl_workspace.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zr_vm_core/log.h"
#include "zr_vm_library/file.h"

#if defined(_WIN32)
#include <direct.h>
#define zr_cli_getcwd _getcwd
#else
#include <unistd.h>
#define zr_cli_getcwd getcwd
#endif

#define ZR_CLI_REPL_WORKSPACE_MAX_FILES 400u
#define ZR_CLI_REPL_WORKSPACE_MAX_DEPTH 16u

void ZrCli_ReplWorkspace_Init(ZrCliReplWorkspace *workspace) {
    if (workspace != ZR_NULL) {
        memset(workspace, 0, sizeof(*workspace));
    }
}

void ZrCli_ReplWorkspace_Free(ZrCliReplWorkspace *workspace) {
    TZrSize index;
    if (workspace == ZR_NULL) {
        return;
    }
    for (index = 0u; index < workspace->fileCount; index++) {
        free(workspace->files[index]);
    }
    free(workspace->files);
    memset(workspace, 0, sizeof(*workspace));
}

static TZrBool workspace_add_file(ZrCliReplWorkspace *workspace, const TZrChar *path) {
    TZrChar *copy;
    TZrChar **grown;
    TZrSize nextCapacity;
    if (workspace->fileCount + 1u > workspace->fileCapacity) {
        nextCapacity = workspace->fileCapacity == 0u ? 32u : workspace->fileCapacity * 2u;
        grown = (TZrChar **)realloc(workspace->files, nextCapacity * sizeof(TZrChar *));
        if (grown == ZR_NULL) {
            return ZR_FALSE;
        }
        workspace->files = grown;
        workspace->fileCapacity = nextCapacity;
    }
    copy = (TZrChar *)malloc(strlen(path) + 1u);
    if (copy == ZR_NULL) {
        return ZR_FALSE;
    }
    memcpy(copy, path, strlen(path) + 1u);
    workspace->files[workspace->fileCount++] = copy;
    return ZR_TRUE;
}

static TZrBool workspace_has_suffix(const TZrChar *path, const TZrChar *suffix) {
    TZrSize pathLength = strlen(path);
    TZrSize suffixLength = strlen(suffix);
    return (TZrBool)(pathLength >= suffixLength && strcmp(path + pathLength - suffixLength, suffix) == 0);
}

static const TZrChar *workspace_basename(const TZrChar *path) {
    const TZrChar *slash = strrchr(path, '/');
    const TZrChar *backslash = strrchr(path, '\\');
    const TZrChar *name = path;
    if (slash != ZR_NULL && slash + 1 > name) {
        name = slash + 1;
    }
    if (backslash != ZR_NULL && backslash + 1 > name) {
        name = backslash + 1;
    }
    return name;
}

static TZrBool workspace_skip_directory(const TZrChar *path) {
    const TZrChar *name = workspace_basename(path);
    return (TZrBool)(strcmp(name, ".git") == 0 || strcmp(name, "third_party") == 0 || strcmp(name, "build") == 0 ||
                     strcmp(name, "node_modules") == 0 || strcmp(name, ".vs") == 0 || strcmp(name, "CMakeFiles") == 0 ||
                     strcmp(name, "out") == 0 || strcmp(name, "dist") == 0 || strcmp(name, "target") == 0 ||
                     strcmp(name, "__pycache__") == 0 || strcmp(name, ".idea") == 0 || strcmp(name, ".cache") == 0);
}

static void workspace_walk(ZrCliReplWorkspace *workspace, const TZrChar *directory, TZrUInt32 depth) {
    SZrLibrary_File_List list;
    TZrSize index;
    if (workspace->fileCount >= ZR_CLI_REPL_WORKSPACE_MAX_FILES || depth > ZR_CLI_REPL_WORKSPACE_MAX_DEPTH) {
        return;
    }
    memset(&list, 0, sizeof(list));
    if (!ZrLibrary_File_ListDirectory((TZrNativeString)directory, ZR_FALSE, &list)) {
        return;
    }
    for (index = 0u; index < list.count && workspace->fileCount < ZR_CLI_REPL_WORKSPACE_MAX_FILES; index++) {
        const TZrChar *path = list.entries[index].path;
        if (list.entries[index].existence == ZR_LIBRARY_FILE_IS_DIRECTORY) {
            if (!workspace_skip_directory(path)) {
                workspace_walk(workspace, path, depth + 1u);
            }
            continue;
        }
        if (list.entries[index].existence != ZR_LIBRARY_FILE_IS_FILE) {
            continue;
        }
        if (workspace_has_suffix(path, ".zr") || workspace_has_suffix(path, ".zrp")) {
            if (workspace->project[0] == '\0' && workspace_has_suffix(path, ".zrp")) {
                snprintf(workspace->project, sizeof(workspace->project), "%s", path);
            }
            (void)workspace_add_file(workspace, path);
        }
    }
    ZrLibrary_File_List_Free(&list);
}

TZrBool ZrCli_ReplWorkspace_Refresh(ZrCliReplWorkspace *workspace) {
    TZrSize index;
    if (workspace == ZR_NULL || workspace->root[0] == '\0') {
        return ZR_FALSE;
    }
    for (index = 0u; index < workspace->fileCount; index++) {
        free(workspace->files[index]);
    }
    workspace->fileCount = 0u;
    workspace->selected = 0u;
    workspace->project[0] = '\0';
    workspace_walk(workspace, workspace->root, 0u);
    return ZR_TRUE;
}

TZrBool ZrCli_ReplWorkspace_Open(ZrCliReplWorkspace *workspace, const TZrChar *path) {
    TZrChar resolved[4096];
    EZrLibrary_File_Exist kind;
    if (workspace == ZR_NULL) {
        return ZR_FALSE;
    }
    if (path == ZR_NULL || path[0] == '\0') {
        if (zr_cli_getcwd(resolved, sizeof(resolved)) == ZR_NULL) {
            return ZR_FALSE;
        }
    } else {
        snprintf(resolved, sizeof(resolved), "%s", path);
    }
    kind = ZrLibrary_File_Exist(resolved);
    if (kind == ZR_LIBRARY_FILE_IS_FILE) {
        TZrChar *slash = strrchr(resolved, '/');
        TZrChar *backslash = strrchr(resolved, '\\');
        TZrChar *cut = slash;
        if (backslash != ZR_NULL && (cut == ZR_NULL || backslash > cut)) {
            cut = backslash;
        }
        if (workspace_has_suffix(resolved, ".zrp")) {
            snprintf(workspace->project, sizeof(workspace->project), "%s", resolved);
        }
        if (cut != ZR_NULL) {
            *cut = '\0';
        }
    } else if (kind != ZR_LIBRARY_FILE_IS_DIRECTORY) {
        return ZR_FALSE;
    }
    snprintf(workspace->root, sizeof(workspace->root), "%s", resolved);
    return ZrCli_ReplWorkspace_Refresh(workspace);
}

const TZrChar *ZrCli_ReplWorkspace_SelectedPath(const ZrCliReplWorkspace *workspace) {
    if (workspace == ZR_NULL || workspace->fileCount == 0u || workspace->selected >= workspace->fileCount) {
        return ZR_NULL;
    }
    return workspace->files[workspace->selected];
}

void ZrCli_ReplWorkspace_Move(ZrCliReplWorkspace *workspace, TZrInt32 delta) {
    if (workspace == ZR_NULL || workspace->fileCount == 0u) {
        return;
    }
    if (delta < 0 && workspace->selected > 0u) {
        workspace->selected--;
    } else if (delta > 0 && workspace->selected + 1u < workspace->fileCount) {
        workspace->selected++;
    }
}

void ZrCli_ReplWorkspace_WriteSummary(const ZrCliReplWorkspace *workspace) {
    if (workspace == ZR_NULL || workspace->root[0] == '\0') {
        ZrCore_Log_Resultf(ZR_NULL, "workspace: none\n");
        return;
    }
    ZrCore_Log_Resultf(ZR_NULL,
                       "workspace: %s\nproject: %s\nfiles: %llu\n",
                       workspace->root,
                       workspace->project[0] != '\0' ? workspace->project : "(none)",
                       (unsigned long long)workspace->fileCount);
}
