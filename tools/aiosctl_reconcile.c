/* aiosctl reconcile: whether this machine is the one that the system was made for.
 *
 * It only reads, ends by itself, and claims no more than it has seen:
 *   MATCH     a plan that is intact and the one of this system, and a whole, steady look at the
 *             machine that agrees with it
 *   DIFFERS   something was seen that is not as planned
 *   PORTABLE  the note of the image says that it was made for no particular machine
 *   UNKNOWN   anything else: what is damaged, withheld, incomplete or changing decides nothing
 */
#define _GNU_SOURCE
#include "aios/inventory.h"
#include "aiosctl_inventory.h"
#include "sha256.h"
#include "../src/service/json.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define NONE AIOS_INVENTORY_NONE
#define DIRECTORY "/usr/share/aios/target/"
enum {PLAN_BYTES=65536,NOTE_BYTES=4096,DEVICES=64,NAMES=256,SEEN=1024};     /* as target_plan.py has them */

/* --- files ------------------------------------------------------------------------------ */
typedef enum {FOUND,ABSENT,DENIED,DAMAGED} file_state;
typedef struct {file_state state;char *text;size_t length;json *top;char why[200];} document;

static void drop(document *d){free(d->text);aios_json_free(d->top);d->text=NULL;d->top=NULL;}
static document bad(document d,file_state s,const char *why){drop(&d);d.state=s;(void)snprintf(d.why,sizeof(d.why),"%s",why);return d;}
static document load(const char *path,size_t most) {
    document d={DAMAGED,NULL,0,NULL,""};struct stat st;
    const int fd=open(path,O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOCTTY);         /* a pipe would keep it waiting */
    if(fd<0)return errno==ENOENT || errno==ENOTDIR?bad(d,ABSENT,"it is not there"):errno==EACCES || errno==EPERM?bad(d,DENIED,"this process may not read it"):bad(d,DAMAGED,strerror(errno));
    if(fstat(fd,&st)!=0 || !S_ISREG(st.st_mode)){(void)close(fd);return bad(d,DAMAGED,"it is no file");}
    if(!(d.text=malloc(most+1))){(void)close(fd);return bad(d,DAMAGED,"there is no memory for it");}
    ssize_t n=0;
    while(d.length<=most && (n=read(fd,d.text+d.length,most+1-d.length))>0)d.length+=(size_t)n;
    (void)close(fd);
    if(n<0)return bad(d,DAMAGED,"reading it failed");
    if(d.length>most)return bad(d,DAMAGED,"it is longer than it may be");
    d.top=aios_json_parse(d.text,d.length,d.why,sizeof(d.why));
    if(!d.top){free(d.text);d.text=NULL;return d;}
    if(d.top->type!=JSON_OBJECT)return bad(d,DAMAGED,"it is no object");
    d.state=FOUND;
    return d;
}

/* --- what may be in them ------------------------------------------------------------------ */
static const char *text_of(const json *j,const char *key){j=aios_json_get(j,key);return j && j->type==JSON_STRING?j->text:NULL;}
static int one_of(const char *t,const char *const *list){for(;t && *list;list++)if(!strcmp(t,*list))return 1;return 0;}
static int spelled(const char *t,const char *with,size_t least,size_t most){return t && strlen(t)>=least && strlen(t)<=most && strspn(t,with)==strlen(t);}
#define DIGITS "0123456789"
#define LOWER "abcdefghijklmnopqrstuvwxyz"
static int digest_like(const char *t){return spelled(t,DIGITS "abcdef",64,64);}
static int number_like(const char *t){return t && !strncmp(t,"0x",2) && spelled(t+2,DIGITS "abcdef",4,4);}
static int name_like(const char *t){return spelled(t,DIGITS LOWER "_.+-",1,64) && !strchr("_.+-",*t);}
static int module_like(const char *t){return spelled(t,DIGITS LOWER "_",1,64);}
static int address_like(const char *t) {        /* dddd:dd:dd.d */
    const char *end=t?strchr(t,':'):NULL;
    if(!end || end-t<4 || end-t>8 || strlen(end)!=8 || end[3]!=':' || end[6]!='.' || end[7]<'0' || end[7]>'7')return 0;
    for(const char *p=t;*p;p++)if(!strchr(DIGITS "abcdef",*p) && p!=end && p!=end+3 && p!=end+6)return 0;
    return 1;
}
static int whole(const json *j,uint32_t least,uint32_t most,uint32_t *out) {
    if(!j || j->type!=JSON_NUMBER || strspn(j->text,DIGITS)!=strlen(j->text) || j->number<least || j->number>most)return 0;
    if(out)*out=(uint32_t)j->number;
    return 1;
}
/* An array of different texts that all look as they should. */
static int texts(const json *j,int (*like)(const char *),uint32_t most) {
    uint32_t n=0;
    if(!j || j->type!=JSON_ARRAY)return 0;
    for(const json *x=j->child;x;x=x->next) {
        if(++n>most || x->type!=JSON_STRING || !like(x->text))return 0;
        for(const json *y=j->child;y!=x;y=y->next)if(!strcmp(x->text,y->text))return 0;
    }
    return 1;
}
static int in_list(const json *list,const char *t) {
    if(list && list->type==JSON_ARRAY)for(const json *x=list->child;x;x=x->next)if(x->type==JSON_STRING && !strcmp(x->text,t))return 1;
    return 0;
}
/* These keys and no others; the ones after the first NULL may be missing. */
static int keys(const json *j,const char *const *must,const char *may) {
    uint32_t n=0,have=0;
    if(!j || j->type!=JSON_OBJECT)return 0;
    for(;must[n];n++)if(!aios_json_get(j,must[n]))return 0;
    for(const json *x=j->child;x;x=x->next)have+=!may || strcmp(x->key,may)!=0;
    return have==n;
}
static const char *const profiles[]={"core","desktop","extended",NULL},*const architectures[]={"x86_64",NULL},*const kinds[]={"gpu","accelerator","network",NULL};

/* The bytes that target_plan.py takes the digest of: keys in order, no spaces, without the
   digest and the evidence. Every text was held against a set of characters that need no escape. */
typedef struct {char *b;size_t n,room;int full;} output;
static void put(output *o,const char *t){const size_t n=strlen(t);if(o->full || n>o->room-o->n){o->full=1;return;}memcpy(o->b+o->n,t,n);o->n+=n;}
static int by_key(const void *a,const void *b){return strcmp((*(const json *const *)a)->key,(*(const json *const *)b)->key);}
static void canonical(output *o,const json *j,int top) {
    const json *of[NAMES];uint32_t n=0;
    switch(j->type) {
    case JSON_STRING:put(o,"\"");put(o,j->text);put(o,"\"");return;
    case JSON_NUMBER:put(o,j->text);return;
    case JSON_ARRAY:case JSON_OBJECT:break;
    default:o->full=1;return;
    }
    for(const json *x=j->child;x;x=x->next) {
        if(top && (!strcmp(x->key,"digest") || !strcmp(x->key,"evidence")))continue;
        if(n==NAMES){o->full=1;return;}
        of[n++]=x;
    }
    if(j->type==JSON_OBJECT)qsort(of,n,sizeof(*of),by_key);
    put(o,j->type==JSON_OBJECT?"{":"[");
    for(uint32_t i=0;i<n;i++) {
        if(i)put(o,",");
        if(j->type==JSON_OBJECT){put(o,"\"");put(o,of[i]->key);put(o,"\":");}
        canonical(o,of[i],0);
    }
    put(o,j->type==JSON_OBJECT?"}":"]");
}
static int digest_fits(const json *plan) {
    char hex[65];output o={malloc(PLAN_BYTES),0,PLAN_BYTES,0};
    if(!o.b)return 0;
    canonical(&o,plan,1);
    aios_sha256_hex(o.b,o.n,hex);free(o.b);
    return !o.full && !strcmp(hex,text_of(plan,"digest"));
}
/* NULL if it is a whole and intact plan, or what is wrong with it. */
static const char *plan_fault(const json *p) {
    static const char *const top[]={"schema","version","mode","profile","target","devices","groups","packages","own_packages","modules","unknown","policy_sha256","digest",NULL};
    static const char *const target[]={"os","architecture",NULL},*const device[]={"kind","vendor","device","count","modules",NULL};
    static const char *const evidence[]={"collected","system","virtual","recorded","addresses",NULL};
    if(!text_of(p,"schema") || strcmp(text_of(p,"schema"),"aios-target-plan"))return "it is no target plan";
    if(!whole(aios_json_get(p,"version"),1,1,NULL))return "it is of a version that this program does not know";
    if(!keys(p,top,"evidence"))return "something is missing in it, or there is more than belongs there";
    const char *mode=text_of(p,"mode");
    const int portable=mode && !strcmp(mode,"portable");
    if(!mode || (!portable && strcmp(mode,"target")))return "it has a mode that does not exist";
    if(!one_of(text_of(p,"profile"),profiles))return "it is for an image that does not exist";
    const json *t=aios_json_get(p,"target"),*devices=aios_json_get(p,"devices"),*e=aios_json_get(p,"evidence");
    if(!keys(t,target,NULL) || !text_of(t,"os") || strcmp(text_of(t,"os"),"linux") || !one_of(text_of(t,"architecture"),architectures))return "it is for a system or an architecture without an image";
    static const char *const lists[]={"groups","packages","own_packages","unknown","modules",NULL};
    for(int i=0;lists[i];i++)if(!texts(aios_json_get(p,lists[i]),i==4?module_like:name_like,DEVICES))return "one of its lists makes no sense";
    if(!digest_like(text_of(p,"policy_sha256")) || !digest_like(text_of(p,"digest")))return "it has no digest";
    if(!devices || devices->type!=JSON_ARRAY)return "it has no list of devices";
    uint32_t n=0;
    for(const json *d=devices->child;d;d=d->next) {
        const json *m=aios_json_get(d,"modules");
        if(++n>DEVICES || !keys(d,device,NULL) || !one_of(text_of(d,"kind"),kinds) || !number_like(text_of(d,"vendor")) || !number_like(text_of(d,"device")) ||
           !whole(aios_json_get(d,"count"),1,DEVICES,NULL) || !texts(m,module_like,DEVICES))return "one of its devices makes no sense";
        for(const json *x=m->child;x;x=x->next)if(!in_list(aios_json_get(p,"modules"),x->text))return "a device asks for a module that the plan does not have";
        for(const json *x=devices->child;x!=d;x=x->next)
            if(!strcmp(text_of(x,"kind"),text_of(d,"kind")) && !strcmp(text_of(x,"vendor"),text_of(d,"vendor")) && !strcmp(text_of(x,"device"),text_of(d,"device")))return "it has the same device twice";
    }
    if(portable) {
        if(e || devices->child)return "a portable plan names no machine";
        for(int i=0;lists[i];i++)if(aios_json_get(p,lists[i])->child)return "a portable plan asks for nothing";
    } else if(e) {
        static const char *const collected[]={"native","imported",NULL},*const systems[]={"linux","darwin",NULL};
        const json *a=aios_json_get(e,"addresses"),*v=aios_json_get(e,"virtual"),*r=aios_json_get(e,"recorded");
        if(!keys(e,evidence,NULL) || !one_of(text_of(e,"collected"),collected) || !one_of(text_of(e,"system"),systems) || (v->type!=JSON_TRUE && v->type!=JSON_FALSE) ||
           (r->type!=JSON_TRUE && r->type!=JSON_FALSE) || a->type!=JSON_OBJECT)return "its evidence makes no sense";
        for(const json *x=a->child;x;x=x->next)if(!texts(x,address_like,DEVICES))return "its evidence makes no sense";
    }
    return digest_fits(p)?NULL:"what is in it is not what its digest was made of";
}
static const char *note_fault(const json *n) {
    static const char *const all[]={"schema","version","mode","profile","architecture","policy_sha256","plan_digest","plan_file_sha256",NULL};
    if(!text_of(n,"schema") || strcmp(text_of(n,"schema"),"aios-image-target"))return "it is no note of an image";
    if(!whole(aios_json_get(n,"version"),1,1,NULL))return "it is of a version that this program does not know";
    if(!keys(n,all,NULL) || !one_of(text_of(n,"profile"),profiles) || !one_of(text_of(n,"architecture"),architectures) || !digest_like(text_of(n,"policy_sha256")))return "something in it makes no sense";
    const char *mode=text_of(n,"mode");
    if(mode && !strcmp(mode,"portable"))return aios_json_get(n,"plan_digest")->type==JSON_NULL && aios_json_get(n,"plan_file_sha256")->type==JSON_NULL?NULL:"it says that there is no plan and names one";
    if(mode && !strcmp(mode,"target"))return digest_like(text_of(n,"plan_digest")) && digest_like(text_of(n,"plan_file_sha256"))?NULL:"it does not name the plan";
    return "it has a mode that does not exist";
}

/* --- the machine ------------------------------------------------------------------------------ */
typedef struct {uint32_t differ,unknown;} verdict;
/* 1 there, 0 not, -1 unknown: from what the installed kernel lists. Nothing is loaded. */
static int module(const aios_inventory *g,const char *root,const char *name) {
    aios_fact release;char path[512],want[80],line[4096];   /* virtio_gpu is in virtio-gpu.ko */
    const int loaded=snprintf(path,sizeof(path),"%s/sys/module/%s",root?root:"",name)<(int)sizeof(path) && access(path,F_OK)==0;
    if(loaded)return 1;
    if(aios_inventory_get(g,0,"os.release",&release)!=AIOS_OK || !release.text)return -1;
    int found=0,read_all=1;
    (void)snprintf(want,sizeof(want),"/%s.ko",name);
    static const char *const file[]={"modules.dep","modules.builtin"};
    for(int i=0;i<2 && found<1;i++) {
        if(snprintf(path,sizeof(path),"%s/usr/lib/modules/%s/%s",root?root:"",release.text,file[i])>=(int)sizeof(path))return -1;
        FILE *f=fopen(path,"re");
        if(!f){read_all=0;continue;}
        while(found<1 && fgets(line,sizeof(line),f)){line[strcspn(line,":")]=0;for(char *p=line;*p;p++)if(*p=='-')*p='_';const char *at=strstr(line,want);if(at && (!at[strlen(want)] || at[strlen(want)]=='.' || at[strlen(want)]=='\n'))found=1;}
        if(ferror(f))read_all=0;
        (void)fclose(f);
    }
    return found?1:read_all?0:-1;       /* that it is missing takes both lists */
}
static const aios_fact *known(const aios_inventory *g,uint32_t id,const char *name,aios_fact *f) {
    return aios_inventory_get(g,id,name,f)==AIOS_OK && (f->state==AIOS_FACT_REPORTED || f->state==AIOS_FACT_DERIVED)?f:NULL;
}
static int numbers(const aios_inventory *g,uint32_t function,uint64_t *vendor,uint64_t *device) {
    aios_fact v,d;
    if(!known(g,function,"pci.vendor",&v) || !known(g,function,"pci.device",&d) || v.text || d.text)return 0;
    *vendor=v.value;*device=d.value;return 1;
}
static void unsure(verdict *r,const char *why){printf("UNKNOWN  %s\n",why);r->unknown++;}
/* Whether what was read can decide anything: 0 if not, and then nothing is compared. */
static int trusted(const aios_inventory *g,verdict *r) {
    aios_inventory_info i;aios_fact f;uint32_t n;
    const uint32_t before=r->unknown;
    if(aios_inventory_describe(g,&i)!=AIOS_OK){unsure(r,"the machine could not be read");return 0;}
    if(i.changing)unsure(r,"devices came or went while the machine was read, also in the last attempt");
    if(i.truncated&(AIOS_INVENTORY_CUT_PCI|AIOS_INVENTORY_CUT_GRAPHICS|AIOS_INVENTORY_CUT_TIME))unsure(r,"the machine could not be read completely; what seems to be missing may be there");
    if(r->unknown!=before)return 0;
    if(!known(g,0,"pci.functions",&f))unsure(r,"the devices on the PCI bus could not be listed");
    else if(aios_inventory_list(g,AIOS_UNIT_PCI_FUNCTION,NULL,0,&n)!=AIOS_OK || n!=f.value)unsure(r,"the number of PCI functions is not the one that was listed");
    if(!known(g,0,"graphics.gpus",&f))unsure(r,"the graphics processors could not be listed");
    else if(aios_inventory_list(g,AIOS_UNIT_GPU,NULL,0,&n)!=AIOS_OK || n!=f.value)unsure(r,"the number of graphics processors is not the one that was listed");
    /* That there is no such list is how a system without a graphics driver looks. */
    if(aios_inventory_get(g,0,"graphics.drm",&f)==AIOS_OK && f.state!=AIOS_FACT_UNAVAILABLE)unsure(r,"the list of graphics devices could not be read");
    return r->unknown==before;
}
/* Functions that do not say what they are could be what is missing. */
static uint32_t silent(const aios_inventory *g,uint32_t nodes) {
    uint32_t n=0;
    for(uint32_t i=0;i<nodes;i++) {
        aios_unit u;aios_fact f;uint64_t v,d;
        if(aios_inventory_unit(g,i,&u)!=AIOS_OK || u.kind!=AIOS_UNIT_PCI_FUNCTION)continue;
        n+=!known(g,i,"pci.class",&f) || !numbers(g,i,&v,&d);
    }
    return n;
}
static void one_device(const aios_inventory *g,uint32_t id,const aios_unit *u,const json *d,verdict *r) {
    aios_fact f;uint32_t ids[64],m=0;const json *modules=aios_json_get(d,"modules");
    const char *kind=text_of(d,"kind");
    const int have=aios_inventory_get(g,id,"gpu.driver",&f)==AIOS_OK;
    if(have && f.state<=AIOS_FACT_DERIVED && f.text) {
        if(modules->child && !in_list(modules,f.text)){printf("DIFFERS  %s %s: bound to %s, which was not planned\n",kind,u->key,f.text);r->differ++;}
        else printf("AS PLANNED  %s %s (%s:%s), driver %s\n",kind,u->key,text_of(d,"vendor"),text_of(d,"device"),f.text);
    } else if(have && f.state==AIOS_FACT_UNAVAILABLE){printf("DIFFERS  %s %s: no driver is bound to it\n",kind,u->key);r->differ++;}
    else {printf("UNKNOWN  %s %s: which driver it is bound to could not be read\n",kind,u->key);r->unknown++;}
    if(aios_inventory_children(g,id,ids,64,&m)!=AIOS_OK && m==0)return;
    for(uint32_t k=0;k<m && k<64;k++)
        if(aios_inventory_get(g,ids[k],"endpoint.access",&f)==AIOS_OK && f.state==AIOS_FACT_DENIED) {
            /* That says something about who asks, and nothing about which machine it is. */
            aios_unit e;(void)aios_inventory_unit(g,ids[k],&e);
            printf("UNKNOWN  %s %s: this process may not open %s, so whether it can be used is not known\n",kind,u->key,e.key);r->unknown++;
        }
}
static void compare(const aios_inventory *g,const char *root,const json *plan,verdict *r) {
    static uint32_t units[SEEN];static unsigned char planned[SEEN];
    static const char *const holes[]={"device-undescribed","function-unclassified","device-unidentified","network-unidentified","graphics-unreadable",NULL};
    static const char *const harmless[]={"driver-unbound","driver-other","source-not-linux","source-virtual","source-recorded","device-unmatched","processors-cut",NULL};
    uint32_t n=0,more;aios_inventory_info info;aios_fact f;uint64_t vendor,device;
    const json *open=aios_json_get(plan,"unknown");
    memset(planned,0,sizeof(planned));
    if(!trusted(g,r) || aios_inventory_describe(g,&info)!=AIOS_OK)return;
    for(uint32_t k=AIOS_UNIT_GPU;k<=AIOS_UNIT_ACCELERATOR;k++) {
        if(aios_inventory_list(g,k,units+n,SEEN-n,&more)!=AIOS_OK || more>SEEN-n){unsure(r,"there are more devices than can be compared");return;}
        n+=more;
    }
    int whole_plan=1;
    for(const json *x=open->child;x;x=x->next) {
        if(one_of(x->text,harmless)){printf("NOTE  the plan says of itself: %s\n",x->text);continue;}
        whole_plan=0;
        if(one_of(x->text,holes))printf("UNKNOWN  the plan was made without knowing all devices: %s\n",x->text);
        else puts("UNKNOWN  the plan has an open question that this program does not know");
        r->unknown++;
    }
    const uint32_t mute=silent(g,info.nodes);
    if(mute){printf("UNKNOWN  %u PCI functions do not say what they are\n",mute);r->unknown++;}
    const char *arch=text_of(aios_json_get(plan,"target"),"architecture");
    if(!known(g,0,"machine.architecture",&f) || !f.text)unsure(r,"architecture: not reported");
    else if(strcmp(f.text,arch)){printf("DIFFERS  architecture: planned %s, found %s\n",arch,f.text);r->differ++;}
    /* A plan of a virtual machine says so, and that is in its digest. */
    const uint64_t virtual=(uint64_t)in_list(open,"source-virtual");
    if(!known(g,0,"machine.virtual",&f))unsure(r,"whether this is a virtual machine is not reported");
    else if(!!f.value!=virtual){printf("DIFFERS  machine: planned for a %s, found a %s\n",virtual?"virtual machine":"physical one",virtual?"physical one":"virtual machine");r->differ++;}
    for(const json *d=aios_json_get(plan,"devices")->child;d;d=d->next) {
        uint32_t wanted=0,found=0,moved=0;char name[96];
        const char *kind=text_of(d,"kind"),*vt=text_of(d,"vendor"),*dt=text_of(d,"device");
        const uint64_t v=strtoull(vt,NULL,16),w=strtoull(dt,NULL,16);
        const int network=!strcmp(kind,"network");
        (void)whole(aios_json_get(d,"count"),1,DEVICES,&wanted);
        (void)snprintf(name,sizeof(name),"%s-%s-%s",kind,vt,dt);
        const json *where=aios_json_get(aios_json_get(aios_json_get(plan,"evidence"),"addresses"),name);
        /* Of network controllers the numbers are compared, and nothing else. */
        for(uint32_t i=0;network && i<info.nodes;i++) {
            aios_unit u;
            if(aios_inventory_unit(g,i,&u)!=AIOS_OK || u.kind!=AIOS_UNIT_PCI_FUNCTION || !numbers(g,i,&vendor,&device) || vendor!=v || device!=w)continue;
            found++;moved+=where && where->child && !in_list(where,u.key);
        }
        for(uint32_t i=0;i<n;i++) {
            aios_unit u;
            if(planned[i] || aios_inventory_unit(g,units[i],&u)!=AIOS_OK || strcmp(aios_unit_name(u.kind),kind) || !numbers(g,u.parent,&vendor,&device) || vendor!=v || device!=w)continue;
            planned[i]=1;found++;moved+=where && where->child && !in_list(where,u.key);
            one_device(g,units[i],&u,d,r);
        }
        if(network && found==wanted)printf("AS PLANNED  %u network controllers %s:%s\n",found,vt,dt);
        if(found!=wanted) {
            const int sure=found>wanted?whole_plan:!mute;
            printf("%s  %s %s:%s: planned %u, found %u\n",sure?"DIFFERS":"UNKNOWN",kind,vt,dt,wanted,found);
            if(sure)r->differ++;else r->unknown++;
        }
        if(moved)printf("NOTE  %s %s:%s: at another bus number than when it was planned; bus numbers were never used to bind anything\n",kind,vt,dt);
    }
    for(uint32_t i=0;i<n;i++) {
        aios_unit u,up;
        if(planned[i] || aios_inventory_unit(g,units[i],&u)!=AIOS_OK || aios_inventory_unit(g,u.parent,&up)!=AIOS_OK)continue;
        /* A picture of the firmware or of software is on any machine, and no device. On the bus there is one behind it. */
        if(up.kind!=AIOS_UNIT_PCI_FUNCTION && known(g,units[i],"gpu.nature",&f) && f.text && (!strcmp(f.text,"software") || !strcmp(f.text,"firmware-framebuffer")))continue;
        if(!numbers(g,u.parent,&vendor,&device)){printf("UNKNOWN  %s %s: it does not say which device it is\n",aios_unit_name(u.kind),u.key);r->unknown++;continue;}
        printf("%s  %s %s (0x%04llx:0x%04llx): not in the plan\n",whole_plan?"DIFFERS":"UNKNOWN",aios_unit_name(u.kind),u.key,(unsigned long long)vendor,(unsigned long long)device);
        if(whole_plan)r->differ++;else r->unknown++;
    }
    for(const json *x=aios_json_get(plan,"modules")->child;x;x=x->next) {
        const int there=module(g,root,x->text);
        if(there<0){printf("UNKNOWN  module %s: the list of modules can not be read\n",x->text);r->unknown++;}
        else if(!there){printf("DIFFERS  module %s: not in this system\n",x->text);r->differ++;}
        else printf("AS PLANNED  module %s is in this system\n",x->text);
    }
}

/* --- the answer --------------------------------------------------------------------------------- */
static int answer(const char *result,const char *plan,const char *of_image,const char *integrity) {
    printf("PLAN_DIGEST=%s\nIMAGE_PLAN_DIGEST=%s\nPLAN_INTEGRITY=%s\nRECONCILE=%s\nCHANGES=NONE\n",plan,of_image,integrity,result);
    return strcmp(result,"MATCH") && strcmp(result,"PORTABLE");
}
int ctl_judge(const char *file,const char *root,int (*scan)(const char *root,aios_inventory **g)) {
    char note_path[512],plan_path[512],hex[65]="";
    if(snprintf(note_path,sizeof(note_path),"%s" DIRECTORY "image.json",root?root:"")>=(int)sizeof(note_path) ||
       snprintf(plan_path,sizeof(plan_path),"%s" DIRECTORY "plan.json",root?root:"")>=(int)sizeof(plan_path)){fputs("the name of the root is too long\n",stderr);return answer("UNKNOWN","unknown","unknown","none");}
    document note=load(note_path,NOTE_BYTES),plan=load(file?file:plan_path,PLAN_BYTES);
    const char *fault=note.state==FOUND?note_fault(note.top):NULL,*said="unknown",*digest="unknown",*integrity="none",*result="UNKNOWN";
    if(fault)note=bad(note,DAMAGED,fault);
    const int portable=note.state==FOUND && !strcmp(text_of(note.top,"mode"),"portable");
    if(note.state==FOUND)said=portable?"none":text_of(note.top,"plan_digest");
    else printf("%s  %s: %s\n",file && note.state==ABSENT?"NOTE":"UNKNOWN",note_path,note.why);
    if(!file && portable) {
        if(plan.state==ABSENT){puts("This system was made for no particular machine, and says so: there is no plan to compare with.");digest="none";integrity="image-note";result="PORTABLE";}
        else printf("UNKNOWN  %s: it is there, and the image says that it has none\n",plan_path);
        goto out;
    }
    if(!file && note.state!=FOUND) {
        puts(plan.state==ABSENT?"UNKNOWN  nothing here says whether this system was made for a particular machine":"UNKNOWN  nothing vouches for the plan that is here, and it is not used");
        goto out;
    }
    if(plan.state==FOUND && (fault=plan_fault(plan.top)))plan=bad(plan,DAMAGED,fault);
    if(plan.state!=FOUND){printf("UNKNOWN  %s: %s\n",file?file:plan_path,plan.why);goto out;}
    digest=text_of(plan.top,"digest");integrity="own-digest";
    aios_sha256_hex(plan.text,plan.length,hex);
    if(!file) {
        if(strcmp(hex,text_of(note.top,"plan_file_sha256")) || strcmp(digest,said) || strcmp(text_of(note.top,"policy_sha256"),text_of(plan.top,"policy_sha256")) ||
           strcmp(text_of(note.top,"profile"),text_of(plan.top,"profile"))){printf("UNKNOWN  %s: it is not the plan that the image was built with\n",plan_path);goto out;}
        integrity="image-note";
    }
    printf("Plan %s, for the %s image\n",digest,text_of(plan.top,"profile"));
    if(!strcmp(text_of(plan.top,"mode"),"portable")) {
        if(portable){puts("The plan is the portable one, and this system says that it was made so.");result="PORTABLE";}
        else puts("UNKNOWN  the plan is the portable one, and this system does not say that it was made so");
        goto out;
    }
    verdict r={0,0};
    if(file && note.state==FOUND && strcmp(digest,said)) {
        printf("UNKNOWN  this system was made %s%s, and not for this plan: it may lack what the plan asks for. Build an image with it: live_image.sh --target-plan FILE\n",portable?"for no particular machine":"for plan ",portable?"":said);
        r.unknown++;
    } else if(file && note.state==ABSENT)puts("NOTE  which plan this system was made with is not known; only the machine is compared");
    else if(file && note.state!=FOUND)r.unknown++;
    aios_inventory *g=NULL;
    if(scan(root,&g)!=AIOS_OK || !g)unsure(&r,"the machine could not be read");
    else {compare(g,root,plan.top,&r);(void)aios_inventory_destroy(g);}
    result=r.differ?"DIFFERS":r.unknown?"UNKNOWN":"MATCH";
out:;
    const int rc=answer(result,digest,said,integrity);
    drop(&note);drop(&plan);
    return rc;
}
