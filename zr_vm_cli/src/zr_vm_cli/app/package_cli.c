#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "app/package_cli.h"
#include "zr_package_bytes.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <process.h>
/* Quote a single CRT argument. No shell is involved. */
static char *quote(const char *in) {
    size_t n=strlen(in); char *out=malloc(n*2+3), *w=out; if(!out) return NULL;
    *w++='"';size_t slashes=0;
    while(*in){ if(*in=='\\'){++slashes;++in;continue;}
        for(size_t j=0;j<slashes*(1+(*in=='"'));++j)*w++='\\'; slashes=0;
        if(*in=='"')*w++='\\'; *w++=*in++; }
    while(slashes--){*w++='\\';*w++='\\';}*w++='"';*w=0;return out;
}
#else
#include <unistd.h>
#include <sys/wait.h>
#endif
int ZrCli_PackageCommand(const char *verb,const char *source) {
    FILE *file=NULL;
#ifdef _WIN32
    char dir[MAX_PATH+1],name[MAX_PATH+1];
    DWORD length=GetTempPathA(sizeof(dir),dir);
    if (!length || length>=sizeof(dir) || !GetTempFileNameA(dir,"zrp",0,name)) return 1;
    file=fopen(name,"wb");
#else
    char name[]="/tmp/zr-package-XXXXXX"; int fd=mkstemp(name);
    if(fd<0) return 1;
    file=fdopen(fd,"wb"); if(!file) close(fd);
#endif
    if(!file){remove(name);return 1;}
    int wrote=fwrite(zr_package_bytes,1,sizeof(zr_package_bytes),file)==sizeof(zr_package_bytes);
    if(fclose(file)!=0 || !wrote){remove(name);return 1;}
    int code=1;
#ifdef _WIN32
    char *script=quote(name), *arg=source?quote(source):NULL;
    if(script && (!source||arg)) {
        const char *args[]={"py","-3","-I",script,verb,arg,NULL};
        intptr_t result=_spawnvp(_P_WAIT,"py.exe",args);
        if(result==-1 && errno==ENOENT) {const char *fallback[]={"python","-I",script,verb,arg,NULL};result=_spawnvp(_P_WAIT,"python.exe",fallback);}
        code=result==-1?127:(int)result;
    }
    free(script);free(arg);
#else
    pid_t pid=fork();
    if(pid==0){execlp("python3","python3","-I",name,verb,source,(char*)NULL);_exit(127);}
    if(pid>0){int status;pid_t done;do {done=waitpid(pid,&status,0);} while(done<0 && errno==EINTR);
        if(done==pid && WIFEXITED(status)) code=WEXITSTATUS(status);}
#endif
    remove(name);if(code==127)fprintf(stderr,"zr package requires Python 3.9 or newer on PATH\n");return code;
}
