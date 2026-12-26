/* The computation with CUDA, through nothing but the public functions of the adapter and
 * the driver's own. NOT VERIFIED: no device has run it yet. */
#include "aios/backends/cuda.h"
#include "kernels.h"
#include "kernel_ptx.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* As documented for the Driver API; results are 0 for success. */
typedef struct {
    int (*push)(void *context);int (*pop)(void **context);
    int (*load)(void **module,const void *image);int (*unload)(void *module);
    int (*function)(void **function,void *module,const char *name);
    int (*launch)(void *function,unsigned gx,unsigned gy,unsigned gz,unsigned bx,unsigned by,unsigned bz,unsigned shared,
                  void *stream,void **parameters,void **extra);
} calls;
/* Of the adapter, found in it, so that this program can do without. */
typedef struct {int (*context)(aios_cuda *,uint32_t,void **);int (*mark)(aios_cuda *,uint32_t,aios_native,aios_native *);} adapter_calls;
typedef struct {calls cu;adapter_calls aios;aios_cuda *adapter;uint32_t device;void *context,*module,*function;} work;

static int open_kernel(const aios_backend_loaded *loaded,void *adapter,uint32_t device,uint32_t engine,void **out,char *why,size_t size) {
    static const char *const names[]={"cuCtxPushCurrent_v2","cuCtxPopCurrent_v2","cuModuleLoadData","cuModuleUnload","cuModuleGetFunction","cuLaunchKernel"};
    void *f[6],*l=dlopen("libcuda.so.1",RTLD_NOW|RTLD_LOCAL),*x;(void)engine;
    if(!l){(void)snprintf(why,size,"no driver");return AIOS_REFUSED;}
    for(int i=0;i<6;i++)if(!(f[i]=dlsym(l,names[i]))){(void)snprintf(why,size,"the driver has no %s",names[i]);return AIOS_REFUSED;}
    void *a[2]={aios_backend_symbol(loaded,"aios_cuda_context"),aios_backend_symbol(loaded,"aios_cuda_mark")};
    if(!a[0] || !a[1]){(void)snprintf(why,size,"another adapter");return AIOS_REFUSED;}
    work *w=calloc(1,sizeof(*w));if(!w)return AIOS_NOMEM;
    _Static_assert(sizeof(w->aios)==sizeof(a),"one pointer each");memcpy(&w->aios,a,sizeof(a));
    _Static_assert(sizeof(w->cu)==sizeof(f),"one pointer each");
    memcpy(&w->cu,f,sizeof(f));w->adapter=adapter;w->device=device;
    int rc=w->aios.context(adapter,device,&w->context),r=rc==AIOS_OK?w->cu.push(w->context):-1;
    if(!r) {
        r=w->cu.load(&w->module,kernel_ptx);
        if(!r && (r=w->cu.function(&w->function,w->module,"aios_step"))!=0)(void)w->cu.unload(w->module);
        (void)w->cu.pop(&x);
    }
    if(r){(void)snprintf(why,size,"the kernel cannot be loaded (CUresult %d)",r);free(w);return AIOS_REFUSED;}
    *out=w;return AIOS_OK;
}
static int submit(void *kernel,aios_native queue,aios_native memory,uint32_t count,uint32_t rounds,aios_native *fence) {
    work *w=kernel;uint64_t at=memory.word[0];void *x,*parameters[3]={&at,&count,&rounds};
    int r=w->cu.push(w->context);if(r)return AIOS_CUDA_ERROR(r);
    r=w->cu.launch(w->function,(count+255)/256,1,1,256,1,1,0,(void*)(uintptr_t)queue.word[0],parameters,NULL);
    (void)w->cu.pop(&x);
    return r?AIOS_CUDA_ERROR(r):w->aios.mark(w->adapter,w->device,queue,fence);
}
static uint64_t device_ns(void *kernel){(void)kernel;return 0;}
static void close_kernel(void *kernel) {
    work *w=kernel;void *x;
    if(w->cu.push(w->context)==0){(void)w->cu.unload(w->module);(void)w->cu.pop(&x);}
    free(w);
}
const device_kernel kernel_cuda={"cuda",open_kernel,submit,device_ns,close_kernel};
