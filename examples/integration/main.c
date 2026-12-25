/* How an application with its own event loop, its own data and its own algorithm
 * uses the runtime. Counts the bytes of a file by value; the counting stands for
 * whatever the application really does, and the runtime knows nothing about it.
 *
 *   - the file is mapped by the application and registered, not copied
 *   - each worker context keeps its result in private memory of the runtime
 *   - the event loop is told about completions through a pipe and never blocks
 *     inside the runtime
 *   - a full queue is normal: the loop takes completions and goes on
 *   - revoked capacity needs no code: work waits, results stay
 *
 *   integration [file] [profile.json] */
#define _POSIX_C_SOURCE 200809L
#include <aios/instance.h>
#include <aios/version.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define SECOND UINT64_C(1000000000)
#define CONTEXTS 4
#define PLACES 32                          /* pieces in flight; the service takes half of that */
#define PIECE ((size_t)16384)
#define NEED(call) do {int rc_=(call);if(rc_!=AIOS_OK){fprintf(stderr,#call ": status %d\n",rc_);return 1;}} while(0)

typedef struct {aios_drone context;aios_block block;uint64_t *count;} worker;
typedef struct {const worker *to;const unsigned char *data;size_t bytes;int used;} piece;

/* The algorithm. The requests of one context are ordered, so that nobody else
   writes to its counters; those of different contexts run at the same time. */
static int count_piece(void *user,aios_lane_view *lane) {
    const piece *p=user;
    for(size_t i=0;i<p->bytes;i++)p->to->count[p->data[i]]++;
    lane->operations=1;
    return AIOS_TASK_DONE;
}
/* The event loop's side. Called by a thread of the runtime: only a byte in a pipe. */
static void wake(void *user) {
    char one=1;ssize_t n=write(*(int*)user,&one,1);(void)n;      /* full: it is awake anyway */
}
/* The file's memory comes back when nobody refers to it any more. */
typedef struct {void *address;int returned;} mapping;
static void unmap(void *user,const void *address,size_t bytes) {
    mapping *m=user;
    if(address==m->address && munmap(m->address,bytes)==0)m->returned++;
}
int main(int argc,char **argv) {
    char why[200];const char *path=argc>1?argv[1]:argv[0];
    aios_profile profile;aios_tuning tuning;
    aios_profile_defaults(&profile);aios_tuning_defaults(&tuning);
    strcpy(profile.name,"integration");
    if(argc>2 && aios_profile_load_tuned(argv[2],&profile,&tuning,why,sizeof(why))!=AIOS_OK) {
        fprintf(stderr,"%s\n",why);return 1;
    }
    if(aios_abi_version()!=AIOS_ABI_VERSION){fputs("built for another ABI\n",stderr);return 1;}
    int file=open(path,O_RDONLY|O_CLOEXEC);struct stat st;
    if(file<0 || fstat(file,&st)!=0 || st.st_size<=0){perror(path);return 1;}
    size_t bytes=(size_t)st.st_size;
    mapping map={mmap(NULL,bytes,PROT_READ,MAP_PRIVATE,file,0),0};
    if(map.address==MAP_FAILED){perror("mmap");return 1;}
    close(file);

    aios_instance *runtime;aios_instance_parts part;
    NEED(aios_instance_open_tuned(&profile,&tuning,&runtime));
    NEED(aios_instance_get(runtime,&part));
    NEED(aios_instance_wait(runtime,30*SECOND));
    /* Completions of its own, so that several components can share one runtime. */
    int bell[2];
    if(pipe(bell)!=0 || fcntl(bell[0],F_SETFL,O_NONBLOCK)!=0 || fcntl(bell[1],F_SETFL,O_NONBLOCK)!=0)return 1;
    aios_async *service;
    NEED(aios_async_create(part.threads,&(aios_async_config){.capacity=PLACES/2,.notify=wake,.user=&bell[1]},
                           part.pool,&service));
    /* Registered, not copied. The one reference is the application's. */
    aios_resource text;aios_reference reading;const void *data;size_t size;
    aios_resource_spec spec={.type=1,.bytes=bytes,.public_rights=AIOS_RIGHT_READ};
    NEED(aios_resource_adopt(part.resources,&spec,&(aios_external){map.address,unmap,&map},&text,&reading));
    NEED(aios_reference_data(part.resources,reading,&data,&size));

    static worker w[CONTEXTS];static piece place[PLACES];
    for(int i=0;i<CONTEXTS;i++) {
        void *p;
        NEED(aios_context_admit(part.authority,&(aios_context_config){4096},&w[i].context));
        NEED(aios_memory_allocate(part.memory,w[i].context,256*sizeof(uint64_t),64,&w[i].block,&p));
        w[i].count=memset(p,0,256*sizeof(uint64_t));
    }
    size_t at=0,pieces=0,done=0,full=0;
    while(at<size || done<pieces) {
        /* As much as there is room for. */
        for(int i=0;i<PLACES && at<size;i++) {
            if(place[i].used)continue;
            place[i]=(piece){&w[pieces%CONTEXTS],(const unsigned char*)data+at,size-at<PIECE?size-at:PIECE,1};
            aios_request id;
            aios_request_spec work={.context=place[i].to->context,.run=count_piece,.user=&place[i],
                                    .width=1,.flags=AIOS_TASK_ORDERED};
            int rc=aios_async_submit(service,&work,&id);
            if(rc!=AIOS_OK)place[i].used=0;
            if(rc==AIOS_BUSY){full++;break;}
            NEED(rc);
            at+=place[i].bytes;pieces++;
        }
        /* Here the application would wait for its sockets and timers as well. */
        struct pollfd f={bell[0],POLLIN,0};char drop[64];
        if(poll(&f,1,30000)<=0){fputs("nothing completed within 30 s\n",stderr);return 1;}
        while(read(bell[0],drop,sizeof(drop))>0){}
        aios_completion c[16];uint32_t n;
        while(aios_async_take(service,c,16,0,&n)==AIOS_OK)
            for(uint32_t i=0;i<n;i++) {
                if(c[i].outcome!=AIOS_TASK_COMPLETED){fprintf(stderr,"a piece failed: %d\n",c[i].code);return 1;}
                ((piece*)c[i].user)->used=0;done++;
            }
    }
    uint64_t total=0,wrong=0,expected[256]={0};
    for(size_t i=0;i<size;i++)expected[((const unsigned char*)data)[i]]++;
    for(int v=0;v<256;v++) {
        uint64_t sum=0;
        for(int i=0;i<CONTEXTS;i++)sum+=w[i].count[v];
        total+=sum;wrong+=sum!=expected[v];
    }
    /* In reverse. Private memory goes with its context. */
    for(int i=0;i<CONTEXTS;i++)NEED(aios_context_retire(part.authority,w[i].context));
    int early=map.returned;
    if(aios_resource_retire(part.resources,NULL,text)!=AIOS_BUSY)return 1;     /* one reference left */
    NEED(aios_reference_release(part.resources,NULL,reading));
    NEED(aios_async_close(service,AIOS_POOL_DRAIN));
    NEED(aios_async_destroy(service));
    NEED(aios_instance_close(runtime,0));
    close(bell[0]);close(bell[1]);
    printf("integration: library %s counted %llu bytes in %zu pieces on %d contexts, %zu times full, %s\n",
           aios_version(),(unsigned long long)total,pieces,CONTEXTS,full,wrong?"WRONG":"correct");
    return !wrong && total==size && !early && map.returned==1?0:1;
}
