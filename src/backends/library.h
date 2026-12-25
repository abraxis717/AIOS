/* What the libraries of all adapters have in common: how options are read, and the entry
 * by which aios_backend_load finds them. Included once in each. */
#ifndef AIOS_BACKENDS_LIBRARY_H
#define AIOS_BACKENDS_LIBRARY_H
#include "aios/backend.h"
#include <stdio.h>
#include <string.h>

/* "key,key=value": fills value[i] for keys[i], with "" for a key without one, and leaves
   NULL for those that are absent. The values point into copy. */
static int aios_backend_options(const char *options,const char *const *keys,size_t n,const char **value,
                                char *copy,size_t room,char *why,size_t size) {
    for(size_t i=0;i<n;i++)value[i]=NULL;
    if(!options)return AIOS_OK;
    if(strlen(options)>=room)return AIOS_INVALID;
    (void)strcpy(copy,options);
    for(char *at=copy,*next;at;at=next) {
        next=strchr(at,',');if(next)*next++=0;
        if(!*at)continue;
        char *is=strchr(at,'=');if(is)*is++=0;
        size_t i=0;while(i<n && strcmp(at,keys[i])!=0)i++;
        if(i==n){if(why && size)(void)snprintf(why,size,"no option \"%.40s\"",at);return AIOS_INVALID;}
        value[i]=is?is:"";
    }
    return AIOS_OK;
}
#define AIOS_BACKEND_LIBRARY(name_,open_,close_) \
    extern const aios_backend_library aios_backend_library_1; \
    const aios_backend_library aios_backend_library_1={sizeof(aios_backend_library),AIOS_BACKEND_VERSION,name_,open_,close_};
#endif
