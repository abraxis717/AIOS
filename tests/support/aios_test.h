/* Minimal shared test harness. Assertions are counted atomically so concurrent
   arms report exact totals; the first failure aborts with its location. */
#ifndef AIOS_TEST_H
#define AIOS_TEST_H
#include <inttypes.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
static atomic_uint_fast64_t aios_checks;
#define CHECK(x) do { \
    atomic_fetch_add_explicit(&aios_checks,1,memory_order_relaxed); \
    if(!(x)){fprintf(stderr,"FAIL %s:%d %s\n",__FILE__,__LINE__,#x);abort();} \
} while(0)
/* For checks inside scheduling-dependent loops: same failure behaviour, but not
   counted, so assertion totals stay reproducible between runs. */
#define MUST(x) do { \
    if(!(x)){fprintf(stderr,"FAIL %s:%d %s\n",__FILE__,__LINE__,#x);abort();} \
} while(0)
#define SUITE_END(name) do { \
    printf("SUITE=%s ASSERTIONS=%" PRIu64 " RESULT=PASS\n",(name), \
           (uint64_t)atomic_load(&aios_checks)); \
} while(0)
#define MIB (UINT64_C(1)<<20)
#endif
