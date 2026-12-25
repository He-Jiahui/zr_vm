/* Read-only workspace metadata. No module is registered with the executing VM. */
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#endif
#include "module/lsp_host_catalog.h"
#include "project/lsp_workspace.h"
#include "zr_vm_library/native_interface.h"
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
#define LIMIT ZR_LIBRARY_NATIVE_INTERFACE_MAX_BYTES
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

ZrLspHostCatalog *ZrLspHostCatalog_Open(const char *root) {
    return ZrLspHostCatalog_Parse(read_catalog(root, NULL, NULL));
}

int ZrLspHostCatalog_Refresh(ZrLspHostCatalog **slot, const char *root, const char *changedRoot) {
    int matched = 0;
    char *bytes = read_catalog(root, changedRoot, &matched);
    if (!matched) {
        free(bytes);
        return 0;
    }
    ZrLspHostCatalog *previous = *slot, *current = ZrLspHostCatalog_Parse(bytes);
    const char *before = ZrLspHostCatalog_Origin(previous), *after = ZrLspHostCatalog_Origin(current);
    if (before && after && !strcmp(before, after)) {
        ZrLspHostCatalog_Free(current);
        return 0;
    }
    *slot = current;
    ZrLspHostCatalog_Free(previous);
    return previous || current;
}
