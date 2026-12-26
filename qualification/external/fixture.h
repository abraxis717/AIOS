/* The fixture is an application: it owns a table, a state for each of its contexts, an
 * algorithm on both, and the knowledge which step needs which. It hands steps to the
 * runtime and compares what comes out with the same steps done one after the other.
 *
 * It builds the runtime from its public parts instead of opening an instance, because it
 * wants to say itself how much capacity there is. That figure is declared, not measured:
 * results with more lanes than the machine has processors say something about order and
 * conservation, nothing about speed. */
#ifndef FIXTURE_H
#define FIXTURE_H
#define _GNU_SOURCE
#include <aios/async.h>
#include <aios/context.h>
#include <aios/control.h>
#include <aios/exchange.h>
#include <aios/host.h>
#include <aios/instance.h>
#include <aios/memory.h>
#include <aios/resource.h>
#include <aios/service.h>
#include <aios/version.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern unsigned long checks;
_Noreturn void wrong(const char *file,int line,const char *what);
/* CHECK counts, NEED is for what has to hold on the way there and in callbacks. */
#define CHECK(x) do {checks++;if(!(x))wrong(__FILE__,__LINE__,#x);} while(0)
#define NEED(x) do {if(!(x))wrong(__FILE__,__LINE__,#x);} while(0)
#define OK(x) do {int rc_=(x);if(rc_!=AIOS_OK){fprintf(stderr,"status %d: ",rc_);wrong(__FILE__,__LINE__,#x);}} while(0)
#define MS UINT64_C(1000000)
#define SECOND (1000*MS)
#define KIB ((size_t)1024)
#define MIB (1024*KIB)
#define PATIENCE (20*SECOND)
uint64_t now_ns(void);
void rest_ns(uint64_t);
#define AWAIT(x) do {uint64_t t_=now_ns();while(!(x)){NEED(now_ns()-t_<PATIENCE);rest_ns(100000);}} while(0)
uint32_t next_random(uint32_t *seed);
/* Of this process, from the kernel. */
typedef struct {uint64_t rss,pss,peak_rss;} footprint;
footprint measure(void);

/* --- host.c: the runtime, and how much of the machine it may use ------------- */
typedef struct {
    uint32_t lanes,contexts;               /* most of each */
    uint32_t requests;                     /* in flight at once; 0: 4 per context, at least 256 */
    uint32_t references,ports;             /* 0: enough */
    uint64_t private_bytes;                /* of all contexts together */
    uint64_t scratch_bytes;
} host_options;
typedef struct {
    aios_platform platform;aios_thread_ops threads;aios_memory_ops memory_ops;
    aios_authority *authority;aios_registry *registry;aios_ledger *ledger;aios_memory *memory;
    aios_directory *directory;aios_exchange *exchange;aios_fms *fms;aios_pool *pool;aios_async *async;
    aios_control *control;aios_control_listener *listener;
    host_options options;
    atomic_uint declared;                  /* processors, one per lane */
    _Atomic uint64_t available;            /* bytes the host has left */
    atomic_uint samples;                   /* how often it was asked */
    atomic_uint lanes,changes,reclaims;    /* as the listener was told */
} host;
void host_open(host *,const host_options *);
/* Declares n processors and waits until that is what is granted. */
void host_lanes(host *,uint32_t n);
void host_admit(host *,aios_drone *,uint64_t private_bytes);
/* Takes everything apart. Anything still in use would show here as AIOS_BUSY. */
void host_close(host *);
aios_instance_parts host_parts(const host *);

/* --- model.c: what the application computes ------------------------------------ */
#define TABLE_WORDS 65536u
#define STATE_WORDS 24
typedef struct {uint64_t word[STATE_WORDS];uint64_t steps,id;} state;
void table_fill(uint32_t *,size_t words);
void state_begin(state *,uint64_t id);
/* One step on a state: reads the table, reads and writes only this state. */
void state_step(const uint32_t *table,state *,uint32_t rounds);
/* A value from others, for steps that have results of other steps as input. */
uint64_t combine(const uint32_t *table,uint64_t seed,const uint64_t *input,uint32_t n,uint32_t rounds);

/* A context of the application with all it has. */
typedef struct {
    host *h;aios_drone context;aios_block block;aios_reference reference;
    const uint32_t *table;state *s;
    atomic_uint inside;                    /* steps running now; never more than one */
    uint32_t rounds,remaining;
    aios_request request;
} actor;
void actor_open(actor *,host *,aios_resource table,uint64_t id);
int actor_step(void *user,aios_lane_view *);         /* aios_task_run; user is the actor */
/* As if it had done n steps, alone. */
int actor_agrees(const actor *,uint64_t id,uint64_t steps);
/* The table, mapped by the application and lent to the runtime. */
typedef struct {uint32_t *words;size_t bytes;atomic_uint returned;aios_resource resource;} table;
void table_open(table *,host *,size_t words);
void table_close(table *,host *);

/* --- service.c: the same for another process -------------------------------------- */
enum {SERVE_STEPS=1,SERVE_WATCH,SERVE_BEGIN,SERVE_ECHO,SERVE_WAIT,SERVE_CRASH};
int serve(const char *name,const char *directory);
extern char service_directory[64];
pid_t server_start(const char *name);
void server_stop(pid_t,int gently);
void service_clean(const char *name);
struct aios_client *client_open(const char *name);

/* --- the stages; each prints a line and may add an object to the report --------- */
void stage_resources(void);
void stage_contexts(void);
void stage_dependencies(void);
void stage_governance(void);
void stage_service(void);
void stage_matrix(void);
void stage_latency(void);
void stage_devices(void);                        /* devices.c, as the next one */
void stage_device_matrix(void);
void stage_soak(uint32_t seconds);
/* Printed to the report if there is one. */
void report(const char *format,...) __attribute__((format(printf,1,2)));
void say(const char *format,...) __attribute__((format(printf,1,2)));       /* to whoever watches */
extern int quiet;                               /* neither of the two: a stage runs as part of another one */
/* Of every request made anywhere here. */
typedef struct {uint64_t accepted,completed,failed,cancelled,duplicates;} tally;
extern tally requests;
/* And of everything that was on a device. */
typedef struct {uint64_t submitted,completed,failed,lost;} device_tally;
extern device_tally device_work;
void count_requests(aios_async *);              /* before it is destroyed */
#endif
