/* The computation with Metal, through nothing but the public functions of the adapter and
 * Metal's own. NOT VERIFIED: no Mac has compiled or run it yet. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "aios/backends/metal.h"
#include "kernels.h"

static NSString *const source = @
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "kernel void aios_step(device uint *x [[buffer(0)]], constant uint &rounds [[buffer(1)]], uint i [[thread_position_in_grid]]) {\n"
    "    uint v = x[i];\n"
    "    for (uint r = 0; r < rounds; r++) v = v * 1664525u + 1013904223u;\n"
    "    x[i] = v;\n"
    "}\n";
@interface AiosKernel : NSObject
@property aios_metal *adapter;
@property uint32_t device;
@property(strong) id<MTLComputePipelineState> pipeline;
@property(strong) id<MTLBuffer> rounds;
@property(strong) id<MTLCommandBuffer> last;
@end
@implementation AiosKernel
@end

static void say(char *why, size_t size, NSError *e, const char *what) {
    const char *text = e ? e.localizedDescription.UTF8String : what;
    size_t n = 0;
    for (; text && text[n] && n + 1 < size && text[n] != '\n'; n++) why[n] = text[n];
    if (size) why[n] = 0;
}
static int open_kernel(const aios_backend_loaded *loaded, void *adapter, uint32_t device, uint32_t engine, void **out, char *why, size_t size) {
    (void)loaded; (void)engine;
    @autoreleasepool {
        void *handle;
        NSError *e = nil;
        const int rc = aios_metal_handle(adapter, device, &handle);
        if (rc != AIOS_OK) return rc;
        id<MTLDevice> d = (__bridge id<MTLDevice>)handle;
        id<MTLLibrary> l = [d newLibraryWithSource:source options:nil error:&e];
        id<MTLFunction> f = l ? [l newFunctionWithName:@"aios_step"] : nil;
        AiosKernel *k = [AiosKernel new];
        k.adapter = adapter;
        k.device = device;
        k.pipeline = f ? [d newComputePipelineStateWithFunction:f error:&e] : nil;
        k.rounds = [d newBufferWithLength:16 options:MTLResourceStorageModeShared];
        if (!k.pipeline || !k.rounds) { say(why, size, e, "the pipeline cannot be made"); return AIOS_REFUSED; }
        *out = (__bridge_retained void *)k;
        return AIOS_OK;
    }
}
/* One at a time: the number of rounds is written in place. */
static int submit(void *kernel, aios_native queue, aios_native memory, uint32_t count, uint32_t rounds, aios_native *fence) {
    @autoreleasepool {
        AiosKernel *k = (__bridge AiosKernel *)kernel;
        *(uint32_t *)k.rounds.contents = rounds;
        id<MTLCommandBuffer> c = [(__bridge id<MTLCommandQueue>)(void *)(uintptr_t)queue.word[0] commandBuffer];
        id<MTLComputeCommandEncoder> e = [c computeCommandEncoder];
        if (!e) return AIOS_NOMEM;
        const NSUInteger most = k.pipeline.maxTotalThreadsPerThreadgroup;
        const MTLSize grid = {count, 1, 1}, group = {most < 256 ? most : 256, 1, 1};
        [e setComputePipelineState:k.pipeline];
        [e setBuffer:(__bridge id<MTLBuffer>)(void *)(uintptr_t)memory.word[0] offset:0 atIndex:0];
        [e setBuffer:k.rounds offset:0 atIndex:1];
        [e dispatchThreads:grid threadsPerThreadgroup:group];
        [e endEncoding];
        const int rc = aios_metal_watch(k.adapter, k.device, (__bridge void *)c, fence);
        if (rc != AIOS_OK) return rc;
        [c commit];
        k.last = c;
        return AIOS_OK;
    }
}
static uint64_t device_ns(void *kernel) {
    @autoreleasepool {
        id<MTLCommandBuffer> c = ((__bridge AiosKernel *)kernel).last;
        const double s = c ? c.GPUEndTime - c.GPUStartTime : 0;
        return s > 0 ? (uint64_t)(s * 1e9) : 0;
    }
}
static void close_kernel(void *kernel) {
    @autoreleasepool { AiosKernel *k = (__bridge_transfer AiosKernel *)kernel; (void)k; }
}
const device_kernel kernel_metal = {"metal", open_kernel, submit, device_ns, close_kernel};
