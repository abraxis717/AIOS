/* Fault-injecting allocator and publication hook linked into the
   aios_core_faultinject build. */
#ifndef AIOS_TEST_FAULT_ALLOC_H
#define AIOS_TEST_FAULT_ALLOC_H
#include <stddef.h>
void *aios_test_calloc(size_t count,size_t size);
void aios_test_free(void *pointer);
int aios_test_publish_fault(void);
void fault_publish_fail_next(void);
void fault_alloc_fail_after(long successes);  /* -1 disables */
long fault_alloc_live(void);
unsigned long fault_alloc_total(void);
#endif
