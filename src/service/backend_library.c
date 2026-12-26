/* Adapters as libraries that are found by name. */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE                    /* RTLD_NODELETE */
#include "aios/backend.h"
#include "aios/api.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct aios_backend_loaded {void *file;const aios_backend_library *library;void *adapter;aios_backend table;};

static int refuse(char *why,size_t size,const char *what,const char *name) {
    if(why && size)(void)snprintf(why,size,"%s: %s",name,what);
    return AIOS_REFUSED;
}
static int plain(const char *name) {
    const size_t n=strlen(name);
    if(!n || n>15)return 0;
    for(size_t i=0;i<n;i++)if(!strchr("abcdefghijklmnopqrstuvwxyz0123456789-",name[i]))return 0;
    return 1;
}
int aios_backend_load(const char *name,const char *options,aios_backend_loaded **out,char *why,size_t size) {
    char file[64];const char *path=name;
    if(out)*out=NULL;
    if(why && size)*why=0;
    if(!name || !out)return AIOS_INVALID;
    if(!strchr(name,'/')) {
        if(!plain(name)){(void)refuse(why,size,"not the name of an adapter",name);return AIOS_INVALID;}
#ifdef __APPLE__
        (void)snprintf(file,sizeof(file),"libaios-%s.1.dylib",name);
#else
        (void)snprintf(file,sizeof(file),"libaios-%s.so.1",name);
#endif
        path=file;
    }
    /* Drivers leave threads and handlers behind: what has been loaded stays. */
    void *l=dlopen(path,RTLD_NOW|RTLD_LOCAL|RTLD_NODELETE);
    if(!l)return refuse(why,size,"its adapter is not installed",name);
    const aios_backend_library *b=dlsym(l,"aios_backend_library_1");
    if(!b || b->size<sizeof(*b) || b->version!=AIOS_BACKEND_VERSION || !b->open || !b->close)
        return refuse(why,size,"no adapter that this version can use",name);
    aios_backend_loaded *h=calloc(1,sizeof(*h));if(!h)return AIOS_NOMEM;
    h->file=l;h->library=b;
    const int rc=b->open(options,&h->adapter,&h->table,why,size);
    if(rc!=AIOS_OK){free(h);return rc;}
    *out=h;return AIOS_OK;
}
int aios_backend_get(const aios_backend_loaded *h,aios_backend *table,void **adapter) {
    if(table)memset(table,0,sizeof(*table));
    if(adapter)*adapter=NULL;
    if(!h)return AIOS_INVALID;
    if(table)*table=h->table;
    if(adapter)*adapter=h->adapter;
    return AIOS_OK;
}
void *aios_backend_symbol(const aios_backend_loaded *h,const char *name){return h && name?dlsym(h->file,name):NULL;}
int aios_backend_unload(aios_backend_loaded *h) {
    if(!h)return AIOS_INVALID;
    const int rc=h->library->close(h->adapter);
    if(rc==AIOS_OK)free(h);
    return rc;
}
