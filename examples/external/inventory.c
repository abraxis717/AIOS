/* What a program can learn about the machine it runs on, and nothing more: it starts no
 * work, opens no device for use and changes nothing. Against the installed library:
 *
 *     cc inventory.c $(pkg-config --cflags --libs aios) -o inventory
 *     ./inventory            what there is and what can be given work
 *     ./inventory --json     the whole snapshot, for another process or another machine
 *
 * On a Mac it is built from the source tree, see docs/inventory.md. */
#include "aios/inventory.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *by(uint32_t address) {
    static const char *const name[]={"unknown","nothing: it can only be named","thread affinity","the device","an engine's queue","a target of its own"};
    return address<sizeof(name)/sizeof(name[0])?name[address]:"unknown";
}
/* A number, or why there is none. An unknown number is never 0. */
static void show(const aios_inventory *g,uint32_t id,const char *fact) {
    aios_fact f;
    if(aios_inventory_get(g,id,fact,&f)!=AIOS_OK)return;
    if(f.state>AIOS_FACT_DERIVED)printf("    %-22s not known: %s\n",fact,f.reason);
    else if(f.text)printf("    %-22s %s\n",fact,f.text);
    else printf("    %-22s %" PRIu64 " %s\n",fact,f.value,f.unit);
}
static int list(const aios_inventory *g,uint32_t kind,uint32_t **ids,uint32_t *n) {
    *ids=NULL;
    if(aios_inventory_list(g,kind,NULL,0,n)!=AIOS_OK)return 0;
    *ids=malloc((*n?*n:1)*sizeof(**ids));
    return *ids && aios_inventory_list(g,kind,*ids,*n,n)==AIOS_OK;
}
static int json(const aios_inventory *g) {
    size_t n;
    if(aios_inventory_json(g,0,NULL,0,&n)!=AIOS_NOMEM)return 1;
    char *t=malloc(n+1);
    const int good=t && aios_inventory_json(g,0,t,n+1,&n)==AIOS_OK && fwrite(t,1,n,stdout)==n && fflush(stdout)==0;
    free(t);
    return !good;
}
int main(int argc,char **argv) {
    aios_inventory *g;aios_inventory_info info;
    if(aios_inventory_create(NULL,&g)!=AIOS_OK || aios_inventory_describe(g,&info)!=AIOS_OK){fputs("this machine can not be read\n",stderr);return 1;}
    if(argc>1){const int rc=strcmp(argv[1],"--json")?2:json(g);(void)aios_inventory_destroy(g);return rc;}
    printf("Snapshot %016" PRIx64 ", version %u: %u nodes%s\n",info.fingerprint,info.version,info.nodes,info.truncated?", INCOMPLETE":"");
    static const char *const sets[]={"cpu.online_set","cpu.online","cpu.allowed","cpu.quota","memory.bytes"};
    puts("Processors");
    for(size_t i=0;i<sizeof(sets)/sizeof(sets[0]);i++)show(g,0,sets[i]);
    uint32_t *ids,n,inside,usable=0;aios_unit u;
    if(!list(g,AIOS_UNIT_PROCESSOR,&ids,&n))return 1;
    for(uint32_t i=0;i<n;i++)if(aios_inventory_unit(g,ids[i],&u)==AIOS_OK)usable+=u.address==AIOS_ADDRESS_AFFINITY;
    printf("    %u of %u can be given a thread by affinity\n",usable,n);free(ids);
    if(!list(g,AIOS_UNIT_MEMORY_NODE,&ids,&n))return 1;
    puts("Memory domains");
    for(uint32_t i=0;i<n;i++) {
        aios_relation near;uint32_t about;
        (void)aios_inventory_unit(g,ids[i],&u);(void)aios_inventory_relations(g,ids[i],AIOS_RELATION_LOCAL,&near,1,&about);
        printf("  %s: %u processors and devices are close to it\n",u.key,about);show(g,ids[i],"memory.bytes");
    }
    free(ids);
    for(uint32_t kind=AIOS_UNIT_GPU;kind<=AIOS_UNIT_ACCELERATOR;kind++) {
        if(!list(g,kind,&ids,&n))return 1;
        printf("%s: %u\n",kind==AIOS_UNIT_GPU?"Graphics processors":"Accelerators",n);
        for(uint32_t i=0;i<n;i++) {
            static const char *const facts[]={"gpu.driver","gpu.attachment","memory.own_bytes","engine.count","slice.count","subslice.count","dss.count","eu.count","eu.threads","units"};
            (void)aios_inventory_unit(g,ids[i],&u);
            printf("  %s takes work by: %s\n    connected              ",u.key,by(u.address));
            for(uint32_t p=u.parent;p!=AIOS_INVENTORY_NONE;){aios_unit up;(void)aios_inventory_unit(g,p,&up);printf("%s%s",p==u.parent?"":" < ",up.key);p=up.parent;}
            puts("");
            for(size_t k=0;k<sizeof(facts)/sizeof(facts[0]);k++)show(g,ids[i],facts[k]);
            /* Listed one by one, and still nothing that a program can send work to. */
            uint32_t eu;
            if(aios_inventory_inside(g,ids[i],AIOS_UNIT_EU,&eu,1,&inside)==AIOS_OK && inside && aios_inventory_unit(g,eu,&u)==AIOS_OK)
                printf("    %u execution units by name, each takes work by: %s\n",inside,by(u.address));
        }
        free(ids);
    }
    return aios_inventory_destroy(g)==AIOS_OK?0:1;
}
