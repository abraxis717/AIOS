/* Adapters found by name, with imitations of the drivers behind them. */
#include "support/aios_test.h"
#include "aios/instance.h"
#include <string.h>

static aios_device_limits limits(void) {
    aios_device_limits l;aios_device_limits_defaults(&l);l.memory_bytes=16*MIB;l.unmeasured=1;return l;
}
static void test_absence(void) {
    aios_backend_loaded *b=(aios_backend_loaded*)&b;char why[512];
    CHECK(aios_backend_load("no-such",NULL,&b,why,sizeof(why))==AIOS_REFUSED && !b && strstr(why,"no-such: its adapter is not installed"));
    CHECK(aios_backend_load("no-such",NULL,&b,NULL,0)==AIOS_REFUSED);
    static const char *const names[]={"","Cuda","../cuda.so x","a_b","0123456789abcdef"};
    for(size_t i=0;i<sizeof(names)/sizeof(names[0]);i++)
        CHECK(aios_backend_load(names[i],NULL,&b,why,sizeof(why))==(strchr(names[i],'/')?AIOS_REFUSED:AIOS_INVALID) && !b);
    CHECK(aios_backend_load(NULL,NULL,&b,why,sizeof(why))==AIOS_INVALID && aios_backend_load("cuda",NULL,NULL,why,sizeof(why))==AIOS_INVALID);
    /* A library, but of something else. */
    CHECK(aios_backend_load(CUDA_MOCK,NULL,&b,why,sizeof(why))==AIOS_REFUSED && !b && strstr(why,"no adapter that this version can use"));
    /* The adapter is there and its driver is not. */
    CHECK(aios_backend_load(CUDA_ADAPTER,"driver=libaios-no-driver.so.1",&b,why,sizeof(why))==AIOS_REFUSED && !b && strstr(why,"no NVIDIA driver"));
    CHECK(aios_backend_load(CUDA_ADAPTER,"speed=fast",&b,why,sizeof(why))==AIOS_INVALID && !b && !strcmp(why,"no option \"speed\""));
    CHECK(aios_backend_unload(NULL)==AIOS_INVALID && aios_backend_get(NULL,NULL,NULL)==AIOS_INVALID);
}
static void test_named(const char *file,const char *name,const char *options,uint32_t devices) {
    aios_backend_loaded *b;aios_backend t;void *a;uint32_t n;char why[512];
    CHECK(aios_backend_load(file,options,&b,why,sizeof(why))==AIOS_OK && !*why);
    CHECK(aios_backend_get(b,&t,&a)==AIOS_OK && a && t.size==sizeof(t) && !strcmp(t.name,name) && t.count(t.context,&n)==AIOS_OK && n==devices);
    char destroy[32];(void)snprintf(destroy,sizeof(destroy),"aios_%s_destroy",name);
    CHECK(aios_backend_symbol(b,destroy) && !aios_backend_symbol(b,"aios_no_such") && !aios_backend_symbol(NULL,destroy));
    CHECK(aios_backend_unload(b)==AIOS_OK);
}
/* An instance goes on without an adapter, and takes those it has with it when it ends. */
static void test_instance(void) {
    aios_profile p;aios_profile_defaults(&p);p.lanes=1;p.contexts=1;p.diagnostics=0;
    aios_instance *i;aios_devices *d;uint32_t n=7;char why[512];const aios_device_limits l=limits();
    CHECK(aios_instance_open(&p,&i)==AIOS_OK);
    CHECK(aios_instance_load_backend(i,"no-such",NULL,&l,&n,why,sizeof(why))==AIOS_REFUSED && !n && *why);
    CHECK(aios_instance_load_backend(i,CUDA_ADAPTER,"driver=" CUDA_MOCK ",management=" CUDA_MOCK,&l,&n,why,sizeof(why))==AIOS_OK && n);
    const uint32_t cuda=n;
    CHECK(aios_instance_load_backend(i,CUDA_ADAPTER,"driver=" CUDA_MOCK ",management=" CUDA_MOCK,&l,&n,why,sizeof(why))!=AIOS_OK && !n);
#ifdef VULKAN_ADAPTER
    CHECK(aios_instance_load_backend(i,VULKAN_ADAPTER,"software,loader=" VULKAN_MOCK,&l,&n,why,sizeof(why))==AIOS_OK && n==3);
#else
    n=0;
#endif
    aios_device all[16];uint32_t many;
    CHECK(aios_instance_devices(i,NULL,&d)==AIOS_OK && aios_devices_list(d,all,16,&many)==AIOS_OK && many==1+cuda+n);
    CHECK(aios_instance_load_backend(i,"cuda",NULL,NULL,&n,why,sizeof(why))==AIOS_INVALID && aios_instance_load_backend(NULL,"cuda",NULL,&l,&n,why,sizeof(why))==AIOS_INVALID);
    CHECK(aios_instance_close(i,0)==AIOS_OK);
}
int main(void) {
    test_absence();
    test_named(CUDA_ADAPTER,"cuda","driver=" CUDA_MOCK ",management=",2);
#ifdef VULKAN_ADAPTER
    test_named(VULKAN_ADAPTER,"vulkan","loader=" VULKAN_MOCK,2);
    test_named(VULKAN_ADAPTER,"vulkan",",software,loader=" VULKAN_MOCK,3);
#endif
    test_instance();
    SUITE_END("backend_library");
}
