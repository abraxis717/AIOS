/* An application whose steps depend on each other, with one table that everybody reads
 * and a state for each of its contexts.
 *
 * Every context goes through rounds of its own. A round is four branches, which may run at
 * the same time, and a join that needs all four; the next round needs the join. The
 * application knows this and says it with each request (.after). The runtime knows
 * nothing about rounds: it runs what is ready, on as many lanes as it may use, and no
 * context waits for another one.
 *
 *   graph [profile.json] */
#include <aios/instance.h>
#include <stdio.h>
#include <string.h>

#define CONTEXTS 6
#define ROUNDS 200
#define BRANCHES 4
#define STEPS (BRANCHES+1)
#define SECOND UINT64_C(1000000000)
#define NEED(call) do {int rc_=(call);if(rc_!=AIOS_OK){fprintf(stderr,#call ": status %d\n",rc_);return 1;}} while(0)

/* The application's data. The table is read by all, so it exists once; a state belongs to
   one context, so nothing but the order of its own steps protects it. */
static uint32_t table[4096];
typedef struct {uint64_t value,part[BRANCHES];} state;
typedef struct item item;
typedef struct {item *of;int branch;} step;
struct item {
    const uint32_t *table;state *s;
    aios_drone context;aios_block block;
    step steps[STEPS];
    aios_request branch[BRANCHES],join;    /* of the round being submitted, and of the one before */
    int next;                              /* how many of its steps have been submitted */
};
/* The algorithm, the same for the runtime and for the reference. */
static void compute(const uint32_t *t,state *s,int branch) {
    if(branch<BRANCHES) {
        uint64_t x=s->value+(uint64_t)branch;
        for(int i=0;i<200;i++)x=x*UINT64_C(6364136223846793005)+t[x>>52];
        s->part[branch]=x;
    } else for(int i=0;i<BRANCHES;i++)s->value=s->value*31+s->part[i];
}
static int run(void *user,aios_lane_view *lane) {
    const step *w=user;
    compute(w->of->table,w->of->s,w->branch);
    lane->operations=1;
    return AIOS_TASK_DONE;
}
int main(int argc,char **argv) {
    char why[200];aios_profile profile;aios_tuning tuning;
    aios_profile_defaults(&profile);aios_tuning_defaults(&tuning);
    if(argc>1 && aios_profile_load_tuned(argv[1],&profile,&tuning,why,sizeof(why))!=AIOS_OK){fprintf(stderr,"%s\n",why);return 1;}
    for(uint32_t i=0;i<4096;i++)table[i]=i*2654435761u;

    aios_instance *runtime;aios_instance_parts part;
    NEED(aios_instance_open_tuned(&profile,&tuning,&runtime));
    NEED(aios_instance_wait(runtime,30*SECOND));
    NEED(aios_instance_get(runtime,&part));
    /* Lent, not copied: no release function, and the table outlives the runtime. */
    aios_resource shared;
    aios_resource_spec spec={.bytes=sizeof(table),.public_rights=AIOS_RIGHT_READ};
    NEED(aios_resource_adopt(part.resources,&spec,&(aios_external){.address=table},&shared,NULL));
    static item items[CONTEXTS];
    for(int i=0;i<CONTEXTS;i++) {
        item *it=&items[i];void *p;const void *t;size_t bytes;aios_reference r;
        NEED(aios_context_admit(part.authority,&(aios_context_config){sizeof(state)},&it->context));
        NEED(aios_memory_allocate(part.memory,it->context,sizeof(state),0,&it->block,&p));
        NEED(aios_resource_acquire(part.resources,shared,&it->context,AIOS_RIGHT_READ,&r));
        NEED(aios_reference_data(part.resources,r,&t,&bytes));
        it->table=t;it->s=memset(p,0,sizeof(state));it->s->value=(uint64_t)i;
        for(int b=0;b<STEPS;b++)it->steps[b]=(step){it,b};
    }
    /* Lanes are granted for contexts that exist, with the next measurement: have it now. */
    NEED(aios_control_poke(part.control));
    /* Submit whatever there is room for, in any order the application likes; take what is done. */
    int submitted=0,done=0,full=0;
    while(done<CONTEXTS*ROUNDS*STEPS) {
        for(int i=0,room=1;room && i<CONTEXTS;i++)
            while(room && items[i].next<ROUNDS*STEPS) {
                item *it=&items[i];const int b=it->next%STEPS;
                aios_request_spec w={.context=it->context,.run=run,.user=&it->steps[b],.width=1};
                if(b==BRANCHES){w.after_count=BRANCHES;memcpy(w.after,it->branch,sizeof(it->branch));}
                else if(it->next>=STEPS){w.after_count=1;w.after[0]=it->join;}
                int rc=aios_async_submit(part.async,&w,b==BRANCHES?&it->join:&it->branch[b]);
                if(rc==AIOS_BUSY){room=0;full++;break;}
                NEED(rc);
                it->next++;submitted++;
                if(b==BRANCHES)break;      /* a round of each in turn */
            }
        aios_completion c[32];uint32_t n;
        NEED(aios_async_take(part.async,c,32,30*SECOND,&n));
        for(uint32_t k=0;k<n;k++,done++)
            if(c[k].outcome!=AIOS_TASK_COMPLETED){fprintf(stderr,"a step failed: %d\n",c[k].code);return 1;}
    }
    int wrong=0;
    for(int i=0;i<CONTEXTS;i++) {
        state s={.value=(uint64_t)i};
        for(int k=0;k<ROUNDS*STEPS;k++)compute(table,&s,k%STEPS);
        wrong+=memcmp(&s,items[i].s,sizeof(s))!=0;
    }
    /* Retiring gives back the memory and the reference of a context. */
    for(int i=0;i<CONTEXTS;i++)NEED(aios_context_retire(part.authority,items[i].context));
    NEED(aios_resource_retire(part.resources,NULL,shared));
    NEED(aios_instance_close(runtime,0));
    printf("graph: %d steps of %d contexts, %d times full, %s as one after the other\n",
           submitted,CONTEXTS,full,wrong?"NOT the same":"the same");
    return wrong!=0;
}
