/* aiosctl inventory and aiosctl reconcile: what the machine is made of, and whether it is
 * the one that an image was made for. Both only read, and both end by themselves. */
#define _GNU_SOURCE
#include "aios/inventory.h"
#include "aiosctl_inventory.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {LONGEST=10};     /* seconds */

/* A driver that never answers is not waited for: the signal ends this process. */
static int look(const char *root,aios_inventory **g) {
    (void)alarm(LONGEST);
    const aios_inventory_config c={.root=root};
    const int rc=aios_inventory_create(&c,g);
    if(rc!=AIOS_OK)fprintf(stderr,"the machine could not be read: status %d\n",rc);
    return rc;
}
typedef int (*form)(const aios_inventory *,char *,size_t,size_t *);
static int stable(const aios_inventory *g,char *b,size_t n,size_t *l){return aios_inventory_json(g,AIOS_INVENTORY_STABLE,b,n,l);}
static int whole(const aios_inventory *g,char *b,size_t n,size_t *l){return aios_inventory_json(g,0,b,n,l);}
int ctl_inventory(int n,char **a) {
    form as=aios_inventory_summary;const char *root=NULL;
    for(int i=0;i<n;i++) {
        if(!strcmp(a[i],"--json"))as=whole;
        else if(!strcmp(a[i],"--stable"))as=stable;
        else if(!strcmp(a[i],"--summary"))as=aios_inventory_summary;
        else if(!strcmp(a[i],"--root") && i+1<n)root=a[++i];
        else return 2;
    }
    aios_inventory *g;size_t length;
    if(look(root,&g)!=AIOS_OK)return 1;
    int rc=as(g,NULL,0,&length);
    char *text=rc==AIOS_NOMEM?malloc(length+1):NULL;
    if(text)rc=as(g,text,length+1,&length);
    (void)aios_inventory_destroy(g);
    if(!text || rc!=AIOS_OK){fputs("the result is too long, or there is no memory for it\n",stderr);free(text);return 1;}
    const int good=fwrite(text,1,length,stdout)==length && fflush(stdout)==0;
    free(text);
    return good?0:1;
}

int ctl_reconcile(int n,char **a) {
    const char *file=NULL,*root=NULL;
    for(int i=0;i<n;i++) {
        if(!strcmp(a[i],"--plan") && i+1<n)file=a[++i];
        else if(!strcmp(a[i],"--root") && i+1<n)root=a[++i];
        else if(strcmp(a[i],"--read-only"))return 2;          /* there is no other way */
    }
    (void)alarm(LONGEST);           /* for the files as well */
    return ctl_judge(file,root,look);
}
