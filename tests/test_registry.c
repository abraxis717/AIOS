/* S1A regression tests: identity reuse, retirement and error propagation. */
#include "aios/api.h"
#include "support/aios_test.h"
#include "support/test_platform.h"

static test_platform tp;
static void test_identity(void) {
    aios_platform p=test_platform_init(&tp);
    aios_registry *r=NULL,*other=NULL;
    CHECK(aios_registry_create(&p,4,&r)==AIOS_OK);
    CHECK(aios_registry_create(&p,4,&other)==AIOS_OK);
    aios_drone a,b,x;
    CHECK(aios_registry_admit(r,4,&a)==AIOS_OK);
    CHECK(aios_registry_admit(other,4,&x)==AIOS_OK);
    CHECK(aios_registry_begin(r,x)==AIOS_FOREIGN);
    CHECK(aios_registry_end(r,x)==AIOS_FOREIGN);
    CHECK(aios_registry_retire(r,x)==AIOS_FOREIGN);
    aios_drone forged=a;forged.generation++;
    CHECK(aios_registry_retire(r,forged)==AIOS_FOREIGN);     /* never issued */
    forged=a;forged.slot=99;CHECK(aios_registry_retire(r,forged)==AIOS_FOREIGN);
    forged=(aios_drone){0};CHECK(aios_registry_retire(r,forged)==AIOS_FOREIGN);
    CHECK(aios_registry_end(r,a)==AIOS_INVALID);             /* not busy */
    CHECK(aios_registry_retire(r,a)==AIOS_OK);
    CHECK(aios_registry_retire(r,a)==AIOS_STALE);            /* duplicate */
    CHECK(aios_registry_admit(r,4,&b)==AIOS_OK);
    CHECK(b.slot==a.slot && b.generation==a.generation+1);
    CHECK(aios_registry_begin(r,a)==AIOS_STALE);             /* no aliasing */
    CHECK(aios_registry_destroy(r)==AIOS_BUSY);
    aios_drone none={1,2,3};
    CHECK(aios_registry_admit(r,0,&none)==AIOS_INVALID);
    CHECK(none.slot==0 && none.generation==0 && none.registry_id==0);
    CHECK(aios_registry_retire(r,b)==AIOS_OK);
    CHECK(aios_registry_retire(other,x)==AIOS_OK);
    CHECK(aios_registry_destroy(r)==AIOS_OK);
    CHECK(aios_registry_destroy(other)==AIOS_OK);
    CHECK(atomic_load(&tp.mutex_created)==atomic_load(&tp.mutex_destroyed));
}
static void test_failures(void) {
    aios_platform p=test_platform_init(&tp);
    aios_registry *r=(aios_registry*)1;
    CHECK(aios_registry_create(&p,0,&r)==AIOS_INVALID && r==NULL);
    CHECK(aios_registry_create(&p,UINT32_MAX,&r)==AIOS_INVALID);
    CHECK(aios_registry_create(NULL,4,&r)==AIOS_INVALID);
    tp.fail_create=1;
    CHECK(aios_registry_create(&p,4,&r)==AIOS_INTERNAL && r==NULL);
    CHECK(aios_registry_create(&p,4,&r)==AIOS_OK);
    aios_drone d;uint32_t n=7;
    tp.fail_lock=1;
    CHECK(aios_registry_admit(r,4,&d)==AIOS_INTERNAL && d.registry_id==0);
    CHECK(aios_registry_count(r,&n)==AIOS_INTERNAL);
    CHECK(aios_registry_destroy(r)==AIOS_INTERNAL);
    tp.fail_lock=0;
    tp.fail_unlock=1;
    CHECK(aios_registry_admit(r,4,&d)==AIOS_INTERNAL && d.registry_id==0);
    test_platform_heal(&tp);
    CHECK(aios_registry_count(r,&n)==AIOS_OK && n==0);
    CHECK(aios_registry_destroy(r)==AIOS_OK);
}
int main(void) {
    test_identity();test_failures();
    SUITE_END("registry");
    return 0;
}
