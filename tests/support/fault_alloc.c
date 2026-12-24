#include "fault_alloc.h"
#include <stdatomic.h>
#include <stdlib.h>
/* Atomic: pool workers allocate too. */
static atomic_long remaining=-1,live=0;
static atomic_ulong total=0;
void *aios_test_calloc(size_t count,size_t size) {
    atomic_fetch_add(&total,1);
    long r=atomic_load(&remaining);
    while(r>0 && !atomic_compare_exchange_weak(&remaining,&r,r-1)){}
    if(r==0)return NULL;
    void *p=calloc(count,size);
    if(p)atomic_fetch_add(&live,1);
    return p;
}
void aios_test_free(void *pointer) {
    if(pointer)atomic_fetch_sub(&live,1);
    free(pointer);
}
static int publish_fault=0;
int aios_test_publish_fault(void){int f=publish_fault;publish_fault=0;return f;}
void fault_publish_fail_next(void){publish_fault=1;}
void fault_alloc_fail_after(long successes){atomic_store(&remaining,successes);}
long fault_alloc_live(void){return atomic_load(&live);}
unsigned long fault_alloc_total(void){return atomic_load(&total);}
