/* Metal behind metal_calls.h. Needs Apple's compiler with ARC, Metal.framework and
 * Foundation.framework, macOS 10.15 or later. NOT VERIFIED on a Mac: docs/metal.md. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "metal_calls.h"
#if !__has_feature(objc_arc)
#error "metal_bridge.m is written for automatic reference counting: -fobjc-arc"
#endif

#define GIVE(object) ((__bridge_retained void *)(object))
#define DEVICE(p) ((__bridge id<MTLDevice>)(p))
#define COMMANDS(p) ((__bridge id<MTLCommandBuffer>)(p))

static uint32_t find(void **device, uint32_t most) {
    @autoreleasepool {
        NSArray<id<MTLDevice>> *all = MTLCopyAllDevices();
        uint32_t n = 0;
        for (id<MTLDevice> d in all)
            if (n < most) device[n++] = GIVE(d);
        return n;
    }
}
static void facts(void *device, metal_facts *out) {
    @autoreleasepool {
        id<MTLDevice> d = DEVICE(device);
        const char *name = d.name.UTF8String;
        *out = (metal_facts){.registry = d.registryID, .working_set = d.recommendedMaxWorkingSetSize,
            .largest_buffer = d.maxBufferLength, .unified = d.hasUnifiedMemory, .low_power = d.isLowPower,
            .removable = d.isRemovable, .headless = d.isHeadless};
        for (int i = 0; name && name[i] && i < METAL_NAME - 1; i++) out->name[i] = name[i];
    }
}
static uint64_t allocated(void *device) {
    @autoreleasepool { return DEVICE(device).currentAllocatedSize; }
}
static void drop(void *object) {
    @autoreleasepool { id gone = (__bridge_transfer id)object; (void)gone; }
}
static void keep(void *object) {
    (void)GIVE((__bridge id)object);
}
static void *queue(void *device, uint32_t commands) {
    @autoreleasepool { return GIVE([DEVICE(device) newCommandQueueWithMaxCommandBufferCount:commands]); }
}
static void *buffer(void *device, uint64_t bytes, int reachable, void **host) {
    @autoreleasepool {
        id<MTLBuffer> b = [DEVICE(device) newBufferWithLength:bytes
            options:reachable ? MTLResourceStorageModeShared : MTLResourceStorageModePrivate];
        *host = b && reachable ? b.contents : NULL;
        return GIVE(b);
    }
}
static void *wrap(void *device, void *host, uint64_t bytes) {
    @autoreleasepool {
        return GIVE([DEVICE(device) newBufferWithBytesNoCopy:host length:bytes
            options:MTLResourceStorageModeShared deallocator:nil]);
    }
}
static void *blits(void *on, const metal_blit *b, uint32_t n) {
    @autoreleasepool {
        id<MTLCommandBuffer> c = [(__bridge id<MTLCommandQueue>)on commandBuffer];
        id<MTLBlitCommandEncoder> e = [c blitCommandEncoder];
        if (!e) return NULL;
        for (uint32_t i = 0; i < n; i++)
            [e copyFromBuffer:(__bridge id<MTLBuffer>)b[i].from sourceOffset:b[i].from_offset
                toBuffer:(__bridge id<MTLBuffer>)b[i].to destinationOffset:b[i].to_offset size:b[i].bytes];
        [e endEncoding];
        return GIVE(c);
    }
}
static int of_device(void *commands, void *device) {
    @autoreleasepool { return COMMANDS(commands).device.registryID == DEVICE(device).registryID; }
}
static void at_end(void *commands, void (*ended)(void *), void *user) {
    @autoreleasepool { [COMMANDS(commands) addCompletedHandler:^(id<MTLCommandBuffer> c) { (void)c; ended(user); }]; }
}
static void commit(void *commands) {
    @autoreleasepool { [COMMANDS(commands) commit]; }
}
static metal_stage stage(void *commands, int64_t *error) {
    @autoreleasepool {
        id<MTLCommandBuffer> c = COMMANDS(commands);
        const MTLCommandBufferStatus s = c.status;
        *error = 0;
        if (s < MTLCommandBufferStatusCommitted) return METAL_OPEN;
        if (s == MTLCommandBufferStatusCompleted) return METAL_DONE;
        if (s != MTLCommandBufferStatusError) return METAL_PENDING;
        NSError *e = c.error;
        const int64_t code = e ? (int64_t)e.code : MTLCommandBufferErrorInternal;
        *error = !e || [e.domain isEqualToString:MTLCommandBufferErrorDomain] ? code : -code;
        return METAL_FAILED;
    }
}
const metal_calls aios_metal_native = {
    .find = find, .facts = facts, .allocated = allocated, .drop = drop, .queue = queue, .buffer = buffer,
    .wrap = wrap, .blits = blits, .of_device = of_device, .keep = keep, .at_end = at_end, .commit = commit, .stage = stage
};
