/* Read-only workspace metadata. No module is registered with the executing VM. */
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#endif
#include "module/lsp_host_catalog.h"
#include "zr_vm_core/artifact_schema.h"
#include "project/lsp_workspace.h"
#include "cJSON/cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif
#define LIMIT (1024u * 1024u)
struct ZrLspHostCatalog {
    char origin[48];
    cJSON *json;
    size_t count;
    ZrLibModuleDescriptor *modules;
};
static cJSON *field(const cJSON *o, const char *k) { return cJSON_GetObjectItemCaseSensitive(o, k); }
static const char *str(const cJSON *o, const char *k) { return cJSON_GetStringValue(field(o, k)); }
static const char *type(const cJSON *o, const char *k) { return str(field(o, k), "type_name"); }
static char *from_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    char *buf = malloc(LIMIT + 1);
    if (buf) {
        size_t n = fread(buf, 1, LIMIT + 1, f);
        if (n > LIMIT || ferror(f)) {
            free(buf);
            buf = NULL;
        } else
            buf[n] = 0;
    }
    fclose(f);
    return buf;
}
static char *from_service(const char *path) {
#ifndef __EMSCRIPTEN__
    char endpoint[40], extra;
    unsigned port;
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    size_t n = fread(endpoint, 1, sizeof(endpoint) - 1, f);
    fclose(f);
    endpoint[n] = 0;
    if (sscanf(endpoint, "127.0.0.1:%u%c", &port, &extra) != 1 || !port || port > 65535)
        return NULL;
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa))
        return NULL;
    SOCKET fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == INVALID_SOCKET) {
        WSACleanup();
        return NULL;
    }
    DWORD timeout = 250;
#else
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return NULL;
    struct timeval timeout = {0, 250000};
#ifdef SO_NOSIGPIPE
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
#endif
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((unsigned short)port);
    char *buf = NULL;
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags = MSG_NOSIGNAL;
#endif
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout)) == 0 &&
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof(timeout)) == 0 &&
        connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0 && send(fd, "manifest\n", 9, flags) == 9) {
        buf = malloc(LIMIT + 1);
        if (buf) {
            size_t used = 0;
            int r = 0;
            while (used < LIMIT && (r = (int)recv(fd, buf + used, (int)(LIMIT - used), 0)) > 0)
                used += (size_t)r;
            if (!used || used == LIMIT || r != 0) {
                free(buf);
                buf = NULL;
            } else
                buf[used] = 0;
        }
    }
#ifdef _WIN32
    closesocket(fd);
    WSACleanup();
#else
    close(fd);
#endif
    return buf;
#else
    (void)path;
    return NULL;
#endif
}
void ZrLspHostCatalog_Free(ZrLspHostCatalog *c) {
    if (!c)
        return;
    for (size_t i = 0; i < c->count; i++) {
        ZrLibModuleDescriptor *m = c->modules + i;
        for (size_t j = 0; j < m->functionCount; j++)
            free((void *)m->functions[j].parameters);
        free((void *)m->functions);
        free((void *)m->types);
        free((void *)m->moduleLinks);
    }
    free(c->modules);
    cJSON_Delete(c->json);
    free(c);
}
const char *ZrLspHostCatalog_Origin(const ZrLspHostCatalog *catalog) {
    return catalog ? catalog->origin : NULL;
}
const ZrLibModuleDescriptor *ZrLspHostCatalog_At(const ZrLspHostCatalog *c, TZrSize index) {
    if (!c || index >= c->count || (c->count == 1 && !c->modules->functionCount && !c->modules->typeCount))
        return NULL;
    return c->modules + index;
}
const ZrLibModuleDescriptor *ZrLspHostCatalog_Find(const ZrLspHostCatalog *c, const char *name) {
    if (c && name)
        for (size_t i = 0; i < c->count; i++)
            if (strcmp(c->modules[i].moduleName, name) == 0)
                return c->modules + i;
    return NULL;
}
static int project_module(ZrLibModuleDescriptor *m, const cJSON *o) {
    m->moduleName = str(o, "name");
    if (!m->moduleName ||
        (strcmp(m->moduleName, "zircon") &&
         (strncmp(m->moduleName, "zircon.", 7) || !m->moduleName[7] || strchr(m->moduleName + 7, '.'))))
        return 0;
    m->documentation = str(o, "documentation");
    m->moduleVersion = str(o, "version");
    m->isContractOnly = 1;
    cJSON *functions = field(o, "functions"), *types = field(o, "types"), *item;
    if (!cJSON_IsArray(functions) || !cJSON_IsArray(types))
        return 0;
    ZrLibFunctionDescriptor *fs = calloc((size_t)cJSON_GetArraySize(functions) + 1, sizeof(*fs));
    m->functions = fs;
    if (!fs)
        return 0;
    cJSON_ArrayForEach(item, functions) {
        ZrLibFunctionDescriptor *d = fs + m->functionCount++;
        d->name = str(item, "name");
        d->returnTypeName = type(item, "return_type");
        d->documentation = str(item, "documentation");
        if (!d->name || !d->returnTypeName)
            return 0;
        cJSON *params = field(item, "parameters"), *p;
        if (!cJSON_IsArray(params))
            return 0;
        ZrLibParameterDescriptor *ps = calloc((size_t)cJSON_GetArraySize(params) + 1, sizeof(*ps));
        d->parameters = ps;
        if (!ps)
            return 0;
        cJSON_ArrayForEach(p, params) {
            ZrLibParameterDescriptor *a = ps + d->parameterCount++;
            a->name = str(p, "name");
            a->typeName = type(p, "type_ref");
            a->documentation = str(p, "documentation");
            if (!a->name || !a->typeName)
                return 0;
        }
    }
    ZrLibTypeDescriptor *ts = calloc((size_t)cJSON_GetArraySize(types) + 1, sizeof(*ts));
    m->types = ts;
    if (!ts)
        return 0;
    cJSON_ArrayForEach(item, types) {
        ZrLibTypeDescriptor *t = ts + m->typeCount++;
        t->name = str(item, "name");
        t->documentation = str(item, "documentation");
        if (!t->name)
            return 0;
        const char *prototype = str(item, "prototype_kind");
        if (prototype && !strcmp(prototype, "class"))
            t->prototypeType = ZR_OBJECT_PROTOTYPE_TYPE_CLASS;
    }
    return 1;
}
/* A ZR assembly can be nested under a ZE project. Only a project marker
 * authorizes consulting an ancestor's catalog. Never cross that boundary. */
static char *read_catalog(const char *root, const char *changedRoot, int *matched) {
    char directory[4096], path[4096];
    if (!root || !*root || strlen(root) > sizeof(directory) - 48)
        return NULL;
    strcpy(directory, root);
    size_t length = strlen(directory);
    int assembly = 1;
    while (length) {
        snprintf(path, sizeof(path), "%s/zircon-project.toml", directory);
        FILE *marker = fopen(path, "rb");
        int project = marker != NULL;
        if (marker)
            fclose(marker);
        if (assembly || project) {
            /* The caller already checked that root is under changedRoot. A local
             * catalog shadows its parent, even on an unrelated parent event. */
            if (changedRoot && ZrLanguageServer_LspWorkspace_IsPathWithinRoot(changedRoot, directory) &&
                ZrLanguageServer_LspWorkspace_IsPathWithinRoot(directory, changedRoot))
                *matched = 1;
            if (project && changedRoot && !*matched)
                return NULL;
            snprintf(path, sizeof(path), "%s/.zircon/zr-language/endpoint", directory);
            char *bytes = from_service(path);
            if (!bytes) {
                snprintf(path, sizeof(path), "%s/.zircon/zr-language/interfaces.json", directory);
                bytes = from_file(path);
            }
            if (bytes || project)
                return bytes;
        }
        assembly = 0;
        while (length && (directory[length - 1] == '/' || directory[length - 1] == '\\'))
            --length;
        while (length && directory[length - 1] != '/' && directory[length - 1] != '\\')
            --length;
        if (!length)
            break;
        directory[--length] = 0;
    }
    return NULL;
}

static ZrLspHostCatalog *parse_catalog(char *bytes) {
    if (!bytes)
        return NULL;
    /* Live and saved publications need the same content identity. The project
     * URI and provider generation are carried separately by the LSP. */
    TZrUInt64 revision = ZrCore_Artifact_HashBytes((const TZrByte *)bytes, strlen(bytes));
    cJSON *json = cJSON_Parse(bytes);
    free(bytes);
    cJSON *rows = field(json, "modules"), *v = field(json, "schema_version");
    if (!cJSON_IsArray(rows) || !cJSON_IsNumber(v) || v->valuedouble != 1) {
        cJSON_Delete(json);
        return NULL;
    }
    ZrLspHostCatalog *c = calloc(1, sizeof(*c));
    if (!c) {
        cJSON_Delete(json);
        return NULL;
    }
    snprintf(c->origin, sizeof(c->origin), ZR_LSP_HOST_CATALOG_ORIGIN_PREFIX "%016llx",
             (unsigned long long)revision);
    c->json = json;
    size_t n = (size_t)cJSON_GetArraySize(rows);
    c->modules = calloc(n + 1, sizeof(*c->modules));
    if (!c->modules)
        goto fail;
    ZrLibModuleDescriptor *r = c->modules;
    r->moduleName = "zircon";
    r->isContractOnly = 1;
    c->count = 1;
    ZrLibModuleLinkDescriptor *links = calloc(n + 1, sizeof(*links));
    r->moduleLinks = links;
    if (!links)
        goto fail;
    int hasRoot = 0;
    cJSON *row;
    cJSON_ArrayForEach(row, rows) {
        const cJSON *module = field(row, "module");
        const char *name = str(module, "name");
        if (!name)
            goto fail;
        if (!strcmp(name, "zircon")) {
            if (hasRoot || !project_module(r, module))
                goto fail;
            hasRoot = 1;
            continue;
        }
        if (ZrLspHostCatalog_Find(c, name))
            goto fail;
        ZrLibModuleDescriptor *m = c->modules + c->count++;
        if (!project_module(m, module))
            goto fail;
        links[r->moduleLinkCount++] = (ZrLibModuleLinkDescriptor){
            .name = m->moduleName + 7, .moduleName = m->moduleName, .documentation = m->documentation};
    }
    return c;
fail:
    ZrLspHostCatalog_Free(c);
    return NULL;
}

ZrLspHostCatalog *ZrLspHostCatalog_Open(const char *root) {
    return parse_catalog(read_catalog(root, NULL, NULL));
}

void ZrLspHostCatalog_Refresh(ZrLspHostCatalog **slot, const char *root, const char *changedRoot) {
    int matched = 0;
    char *bytes = read_catalog(root, changedRoot, &matched);
    if (!matched) {
        free(bytes);
        return;
    }
    ZrLspHostCatalog *previous = *slot;
    *slot = parse_catalog(bytes);
    ZrLspHostCatalog_Free(previous);
}
