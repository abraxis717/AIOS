#include "fault_alloc.h"
#include <stdlib.h>
static long remaining=-1,live=0;
static unsigned long total=0;
void *aios_test_calloc(size_t count,size_t size) {
    total++;
    if(remaining==0)return NULL;
    if(remaining>0)remaining--;
    void *p=calloc(count,size);
    if(p)live++;
    return p;
}
void aios_test_free(void *pointer) {
    if(pointer)live--;
    free(pointer);
}
static int publish_fault=0;
int aios_test_publish_fault(void){int f=publish_fault;publish_fault=0;return f;}
void fault_publish_fail_next(void){publish_fault=1;}
void fault_alloc_fail_after(long successes){remaining=successes;}
long fault_alloc_live(void){return live;}
unsigned long fault_alloc_total(void){return total;}
