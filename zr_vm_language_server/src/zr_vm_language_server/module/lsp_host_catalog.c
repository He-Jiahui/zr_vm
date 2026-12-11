/* Read-only workspace metadata. No module is registered with the executing VM. */
#include "module/lsp_host_catalog.h"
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
struct ZrLspHostCatalog { cJSON *json; size_t count; ZrLibModuleDescriptor *modules; };
static cJSON *field(const cJSON *o, const char *k) { return cJSON_GetObjectItemCaseSensitive(o,k); }
static const char *str(const cJSON *o, const char *k) { return cJSON_GetStringValue(field(o,k)); }
static const char *type(const cJSON *o,const char *k) { return str(field(o,k),"type_name"); }
static char *from_file(const char *path) {
    FILE *f=fopen(path,"rb"); if(!f)return NULL;
    char *buf=malloc(LIMIT+1); if(buf){ size_t n=fread(buf,1,LIMIT+1,f); if(n>LIMIT || ferror(f)){ free(buf);buf=NULL; }else buf[n]=0; } fclose(f);return buf;
}
static char *from_service(const char *path) {
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    char endpoint[40], extra; unsigned port;
    FILE *f=fopen(path,"rb"); if(!f)return NULL;
    size_t n=fread(endpoint,1,sizeof(endpoint)-1,f);fclose(f);endpoint[n]=0;
    if(sscanf(endpoint,"127.0.0.1:%u%c",&port,&extra)!=1 || !port || port>65535)return NULL;
    int fd=socket(AF_INET,SOCK_STREAM,0);if(fd<0)return NULL;
    struct sockaddr_in addr={0};addr.sin_family=AF_INET;addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);addr.sin_port=htons((unsigned short)port);
    struct timeval timeout={0,250000};char *buf=NULL;
    if(setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout))==0 && setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof(timeout))==0 && connect(fd,(struct sockaddr*)&addr,sizeof(addr))==0 && send(fd,"manifest\n",9,0)==9){
        buf=malloc(LIMIT+1);if(buf){size_t used=0;ssize_t r;while(used<LIMIT && (r=recv(fd,buf+used,LIMIT-used,0))>0)used+=(size_t)r;
        if(!used || used==LIMIT || r!=0){free(buf);buf=NULL;}else buf[used]=0;}
    }close(fd);return buf;
#else
    (void)path;return NULL;
#endif
}
void ZrLspHostCatalog_Free(ZrLspHostCatalog *c){if(!c)return;for(size_t i=0;i<c->count;i++){
    ZrLibModuleDescriptor *m=c->modules+i;for(size_t j=0;j<m->functionCount;j++)free((void*)m->functions[j].parameters);
    free((void*)m->functions);free((void*)m->types);free((void*)m->moduleLinks);
}free(c->modules);cJSON_Delete(c->json);free(c);}
const ZrLibModuleDescriptor *ZrLspHostCatalog_Find(const ZrLspHostCatalog *c,const char *name){if(c && name)for(size_t i=0;i<c->count;i++)if(strcmp(c->modules[i].moduleName,name)==0)return c->modules+i;return NULL;}
static int project_module(ZrLibModuleDescriptor *m,const cJSON *o){
    m->moduleName=str(o,"name");if(!m->moduleName || strncmp(m->moduleName,"zircon.",7) || !m->moduleName[7] || strchr(m->moduleName+7,'.'))return 0;
    m->documentation=str(o,"documentation");m->moduleVersion=str(o,"version");m->isContractOnly=1;
    cJSON *functions=field(o,"functions"), *types=field(o,"types"),*item;
    if(!cJSON_IsArray(functions)||!cJSON_IsArray(types))return 0;
    ZrLibFunctionDescriptor *fs=calloc((size_t)cJSON_GetArraySize(functions)+1,sizeof(*fs));m->functions=fs;if(!fs)return 0;
    cJSON_ArrayForEach(item,functions){ZrLibFunctionDescriptor *d=fs+m->functionCount++;d->name=str(item,"name");d->returnTypeName=type(item,"return_type");d->documentation=str(item,"documentation");if(!d->name || !d->returnTypeName)return 0;
        cJSON *params=field(item,"parameters"),*p;if(!cJSON_IsArray(params))return 0;
        ZrLibParameterDescriptor *ps=calloc((size_t)cJSON_GetArraySize(params)+1,sizeof(*ps)); d->parameters=ps;if(!ps)return 0;
        cJSON_ArrayForEach(p,params){ZrLibParameterDescriptor *a=ps+d->parameterCount++;a->name=str(p,"name");a->typeName=type(p,"type_ref");a->documentation=str(p,"documentation");if(!a->name||!a->typeName)return 0;}
    }
    ZrLibTypeDescriptor *ts=calloc((size_t)cJSON_GetArraySize(types)+1,sizeof(*ts));m->types=ts;if(!ts)return 0;
    cJSON_ArrayForEach(item,types){ZrLibTypeDescriptor *t=ts+m->typeCount++;t->name=str(item,"name");t->documentation=str(item,"documentation");if(!t->name)return 0;}
    return 1;
}
ZrLspHostCatalog *ZrLspHostCatalog_Open(const char *root){
    char path[4096];if(!root || strlen(root)>sizeof(path)-48)return NULL;
    snprintf(path,sizeof(path),"%s/.zircon/zr-language/endpoint",root);char *bytes=from_service(path);
    if(!bytes){snprintf(path,sizeof(path),"%s/.zircon/zr-language/interfaces.json",root);bytes=from_file(path);}if(!bytes)return NULL;
    cJSON *json=cJSON_Parse(bytes);free(bytes);cJSON *rows=field(json,"modules"),*v=field(json,"schema_version");if(!cJSON_IsArray(rows)||!cJSON_IsNumber(v)||v->valuedouble!=1){cJSON_Delete(json);return NULL;}
    ZrLspHostCatalog *c=calloc(1,sizeof(*c));if(!c){cJSON_Delete(json);return NULL;}c->json=json;
    size_t n=(size_t)cJSON_GetArraySize(rows);c->modules=calloc(n+1,sizeof(*c->modules));if(!c->modules)goto fail;
    ZrLibModuleDescriptor *r=c->modules;r->moduleName="zircon";r->isContractOnly=1;c->count=1;
    ZrLibModuleLinkDescriptor *links=calloc(n+1,sizeof(*links));r->moduleLinks=links;if(!links)goto fail;
    ZrLibTypeDescriptor *base=calloc(1,sizeof(*base));r->types=base;if(!base)goto fail;base->name="Component";base->prototypeType=ZR_OBJECT_PROTOTYPE_TYPE_CLASS;r->typeCount=1;
    cJSON *row;cJSON_ArrayForEach(row,rows){ZrLibModuleDescriptor *m=c->modules+c->count++;if(!project_module(m,field(row,"module")))goto fail;
        links[r->moduleLinkCount++]=(ZrLibModuleLinkDescriptor){.name=m->moduleName+7,.moduleName=m->moduleName,.documentation=m->documentation};}
    return c;
fail:ZrLspHostCatalog_Free(c);return NULL;
}
