/* aiosctl inventory and aiosctl reconcile: what the machine is made of, and whether it is
 * the one that an image was made for. Both only read, and both end by themselves. */
#define _GNU_SOURCE
#include "aios/inventory.h"
#include "aiosctl_inventory.h"
#include "../src/service/json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NONE AIOS_INVENTORY_NONE
#define PLAN "/usr/share/aios/target/plan.json"
enum {LONGEST=10,PLAN_BYTES=65536,DEVICES=256};     /* seconds, bytes, devices of a plan */

/* A driver that never answers is not waited for: the signal ends this process. */
static int look(const char *root,aios_inventory **g) {
    (void)alarm(LONGEST);
    const aios_inventory_config c={.root=root};
    const int rc=aios_inventory_create(&c,g);
    if(rc!=AIOS_OK)fprintf(stderr,"the machine could not be read: status %d\n",rc);
    return rc==AIOS_OK;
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
    if(!look(root,&g))return 1;
    int rc=as(g,NULL,0,&length);
    char *text=rc==AIOS_NOMEM?malloc(length+1):NULL;
    if(text)rc=as(g,text,length+1,&length);
    (void)aios_inventory_destroy(g);
    if(!text || rc!=AIOS_OK){fputs("the result is too long, or there is no memory for it\n",stderr);free(text);return 1;}
    const int good=fwrite(text,1,length,stdout)==length && fflush(stdout)==0;
    free(text);
    return good?0:1;
}

/* --- the plan of an image and this machine ---------------------------------------------- */
typedef struct {uint32_t differ,unknown;} verdict;
static const char *text_of(const json *j,const char *key){j=aios_json_get(j,key);return j && j->type==JSON_STRING?j->text:NULL;}
static int hex(const char *t,uint64_t *v){char *end;if(!t || strncmp(t,"0x",2))return -1;*v=strtoull(t,&end,16);return *end?-1:0;}
static int in_list(const json *list,const char *t) {
    if(list && list->type==JSON_ARRAY)for(const json *x=list->child;x;x=x->next)if(x->type==JSON_STRING && !strcmp(x->text,t))return 1;
    return 0;
}
/* 1 there, 0 not, -1 unknown: from what the installed kernel lists. Nothing is loaded. */
static int module(const aios_inventory *g,const char *root,const char *name) {
    aios_fact release;char path[512],want[80],line[4096];   /* virtio_gpu is in virtio-gpu.ko */
    const int loaded=snprintf(path,sizeof(path),"%s/sys/module/%s",root?root:"",name)<(int)sizeof(path) && access(path,F_OK)==0;
    if(loaded)return 1;
    if(aios_inventory_get(g,0,"os.release",&release)!=AIOS_OK || !release.text)return -1;
    int found=-1;
    (void)snprintf(want,sizeof(want),"/%s.ko",name);
    static const char *const file[]={"modules.dep","modules.builtin"};
    for(int i=0;i<2 && found<1;i++) {
        if(snprintf(path,sizeof(path),"%s/usr/lib/modules/%s/%s",root?root:"",release.text,file[i])>=(int)sizeof(path))return -1;
        FILE *f=fopen(path,"re");
        if(!f)continue;
        if(found<0)found=0;
        while(found<1 && fgets(line,sizeof(line),f)){line[strcspn(line,":")]=0;for(char *p=line;*p;p++)if(*p=='-')*p='_';const char *at=strstr(line,want);if(at && (!at[strlen(want)] || at[strlen(want)]=='.' || at[strlen(want)]=='\n'))found=1;}
        (void)fclose(f);
    }
    return found;
}
static int matches(const aios_inventory *g,uint32_t unit,uint64_t vendor,uint64_t device) {
    aios_unit x;aios_fact v,d;
    return aios_inventory_unit(g,unit,&x)==AIOS_OK && aios_inventory_get(g,x.parent,"pci.vendor",&v)==AIOS_OK && v.state==AIOS_FACT_REPORTED && v.value==vendor &&
           aios_inventory_get(g,x.parent,"pci.device",&d)==AIOS_OK && d.state==AIOS_FACT_REPORTED && d.value==device;
}
static void compare(const aios_inventory *g,const char *root,const json *plan,verdict *r) {
    static uint32_t units[DEVICES];static unsigned char planned[DEVICES];
    uint32_t n=0,more;aios_inventory_info info;aios_fact f;
    memset(planned,0,sizeof(planned));
    (void)aios_inventory_describe(g,&info);
    for(uint32_t k=AIOS_UNIT_GPU;k<=AIOS_UNIT_ACCELERATOR;k++)
        if(aios_inventory_list(g,k,units+n,DEVICES-n,&more)==AIOS_OK){n+=more;if(n>DEVICES){n=DEVICES;info.truncated|=AIOS_INVENTORY_CUT_GRAPHICS;}}
    const char *arch=text_of(aios_json_get(plan,"target"),"architecture");
    if(aios_inventory_get(g,0,"machine.architecture",&f)!=AIOS_OK || !f.text || !arch){puts("UNKNOWN  architecture: not reported");r->unknown++;}
    else if(strcmp(f.text,arch)){printf("DIFFERS  architecture: planned %s, found %s\n",arch,f.text);r->differ++;}
    if(info.truncated&(AIOS_INVENTORY_CUT_PCI|AIOS_INVENTORY_CUT_GRAPHICS|AIOS_INVENTORY_CUT_TIME)){puts("UNKNOWN  the machine could not be read completely; what seems to be missing may be there");r->unknown++;}
    const json *devices=aios_json_get(plan,"devices");
    for(const json *d=devices && devices->type==JSON_ARRAY?devices->child:NULL;d;d=d->next) {
        uint64_t vendor,device;const json *count=aios_json_get(d,"count"),*modules=aios_json_get(d,"modules"),*where;
        const char *kind=text_of(d,"kind"),*vt=text_of(d,"vendor"),*dt=text_of(d,"device");
        if(!kind || hex(vt,&vendor)!=0 || hex(dt,&device)!=0 || !count || count->type!=JSON_NUMBER){puts("UNKNOWN  an entry of the plan makes no sense");r->unknown++;continue;}
        char name[96];uint32_t found=0,moved=0,places=0;
        (void)snprintf(name,sizeof(name),"%s-%s-%s",kind,vt,dt);
        where=aios_json_get(aios_json_get(aios_json_get(plan,"evidence"),"addresses"),name);
        for(const json *x=where && where->type==JSON_ARRAY?where->child:NULL;x;x=x->next)places++;
        /* Of network controllers the numbers are compared, and nothing else. */
        for(uint32_t i=0;!strcmp(kind,"network") && i<info.nodes;i++) {
            aios_unit u;aios_fact v;
            if(aios_inventory_unit(g,i,&u)!=AIOS_OK || u.kind!=AIOS_UNIT_PCI_FUNCTION || aios_inventory_get(g,i,"pci.vendor",&v)!=AIOS_OK || v.state!=AIOS_FACT_REPORTED || v.value!=vendor ||
               aios_inventory_get(g,i,"pci.device",&v)!=AIOS_OK || v.state!=AIOS_FACT_REPORTED || v.value!=device)continue;
            found++;
            if(places && !in_list(where,u.key))moved++;
        }
        for(uint32_t i=0;i<n;i++) {
            aios_unit u;
            if(planned[i] || !matches(g,units[i],vendor,device) || aios_inventory_unit(g,units[i],&u)!=AIOS_OK || strcmp(aios_unit_name(u.kind),kind))continue;
            planned[i]=1;found++;
            if(places && !in_list(where,u.key))moved++;
            if(aios_inventory_get(g,units[i],"gpu.driver",&f)!=AIOS_OK || !f.text){printf("DIFFERS  %s %s: no driver is bound to it\n",kind,u.key);r->differ++;}
            else if(modules && modules->child && !in_list(modules,f.text)){printf("DIFFERS  %s %s: bound to %s, which was not planned\n",kind,u.key,f.text);r->differ++;}
            else printf("AS PLANNED  %s %s (%s:%s), driver %s\n",kind,u.key,vt,dt,f.text);
            for(uint32_t c=0,ids[64],m=0;c==0 && aios_inventory_children(g,units[i],ids,64,&m)==AIOS_OK;c++)
                for(uint32_t k=0;k<m && k<64;k++)
                    if(aios_inventory_get(g,ids[k],"endpoint.access",&f)==AIOS_OK && f.state==AIOS_FACT_DENIED) {
                        aios_unit e;(void)aios_inventory_unit(g,ids[k],&e);printf("DIFFERS  %s %s: this process may not open %s\n",kind,u.key,e.key);r->differ++;
                    }
        }
        const uint32_t wanted=(uint32_t)count->number;
        if(found==wanted && !strcmp(kind,"network"))printf("AS PLANNED  %u network controllers %s:%s\n",found,vt,dt);
        if(found<wanted){printf("%s  %s %s:%s: planned %u, found %u\n",info.truncated?"UNKNOWN":"DIFFERS",kind,vt,dt,wanted,found);if(info.truncated)r->unknown++;else r->differ++;}
        else if(found>wanted){printf("DIFFERS  %s %s:%s: planned %u, found %u\n",kind,vt,dt,wanted,found);r->differ++;}
        if(moved)printf("NOTE  %s %s:%s: at another bus number than when it was planned; bus numbers were never used to bind anything\n",kind,vt,dt);
    }
    for(uint32_t i=0;i<n;i++) {
        aios_unit u,up;aios_fact v,d;
        /* A picture of the firmware or of software is on any machine, and no device. */
        if(aios_inventory_get(g,units[i],"gpu.nature",&v)==AIOS_OK && v.text && (!strcmp(v.text,"software") || !strcmp(v.text,"firmware-framebuffer")))continue;
        if(planned[i] || aios_inventory_unit(g,units[i],&u)!=AIOS_OK || aios_inventory_unit(g,u.parent,&up)!=AIOS_OK)continue;
        if(aios_inventory_get(g,u.parent,"pci.vendor",&v)==AIOS_OK && v.state==AIOS_FACT_REPORTED && aios_inventory_get(g,u.parent,"pci.device",&d)==AIOS_OK)
            printf("DIFFERS  %s %s (0x%04llx:0x%04llx): not in the plan\n",aios_unit_name(u.kind),u.key,(unsigned long long)v.value,(unsigned long long)d.value);
        else printf("DIFFERS  %s %s: not in the plan\n",aios_unit_name(u.kind),u.key);
        r->differ++;
    }
    const json *modules=aios_json_get(plan,"modules");
    for(const json *x=modules && modules->type==JSON_ARRAY?modules->child:NULL;x;x=x->next) {
        if(x->type!=JSON_STRING || strlen(x->text)>64 || strspn(x->text,"abcdefghijklmnopqrstuvwxyz0123456789_")!=strlen(x->text)){puts("UNKNOWN  a module of the plan has no proper name");r->unknown++;continue;}
        const int there=module(g,root,x->text);
        if(there<0){printf("UNKNOWN  module %s: this system does not list its modules\n",x->text);r->unknown++;}
        else if(!there){printf("DIFFERS  module %s: not in this system\n",x->text);r->differ++;}
        else printf("AS PLANNED  module %s is in this system\n",x->text);
    }
}
int ctl_reconcile(int n,char **a) {
    const char *file=NULL,*root=NULL;
    for(int i=0;i<n;i++) {
        if(!strcmp(a[i],"--plan") && i+1<n)file=a[++i];
        else if(!strcmp(a[i],"--root") && i+1<n)root=a[++i];
        else if(strcmp(a[i],"--read-only"))return 2;          /* there is no other way */
    }
    if(!file && access(PLAN,F_OK)!=0) {
        puts("This system was not made for a particular machine: there is no plan to compare with.\nRECONCILE=PORTABLE\nCHANGES=NONE");
        return 0;
    }
    char error[200];size_t length;
    char *text=aios_json_read_file(file?file:PLAN,&length,error,sizeof(error));
    json *plan=text && length<=PLAN_BYTES?aios_json_parse(text,length,error,sizeof(error)):NULL;
    if(text && length>PLAN_BYTES)(void)snprintf(error,sizeof(error),"longer than a plan may be");
    free(text);
    const char *schema=text_of(plan,"schema"),*mode=text_of(plan,"mode");
    const json *version=aios_json_get(plan,"version");
    if(!plan || !schema || strcmp(schema,"aios-target-plan") || !version || version->type!=JSON_NUMBER || version->number<1 || version->number>1 || !mode) {
        fprintf(stderr,"%s: %s\n",file?file:PLAN,plan?"no plan of a version that this program knows":error);
        aios_json_free(plan);puts("RECONCILE=UNKNOWN\nCHANGES=NONE");return 1;
    }
    aios_inventory *g;
    if(!look(root,&g)){aios_json_free(plan);puts("RECONCILE=UNKNOWN\nCHANGES=NONE");return 1;}
    verdict r={0,0};
    printf("Plan %.16s, %s\n",text_of(plan,"digest")?text_of(plan,"digest"):"without a digest",mode);
    if(!strcmp(mode,"portable"))puts("It was made for no particular machine.");
    else compare(g,root,plan,&r);
    printf("RECONCILE=%s\nCHANGES=NONE\n",!strcmp(mode,"portable")?"PORTABLE":r.differ?"DIFFERS":r.unknown?"UNKNOWN":"MATCH");
    aios_json_free(plan);(void)aios_inventory_destroy(g);
    return r.differ || r.unknown?1:0;
}
