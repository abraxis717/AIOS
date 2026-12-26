/* The part of Metal that AIOS uses, declared anew; see the note in Foundation.h beside
 * this. NOT Apple's header. The names, types and numbers were compared with the bindings
 * that the project objc2 generates from Apple's (objc2-metal 0.3.1):
 * tests/mocks/metal_stub/compare.py. */
#ifndef STUB_METAL_H
#define STUB_METAL_H
#import <Foundation/Foundation.h>
typedef enum MTLCommandBufferStatus : NSUInteger {
    MTLCommandBufferStatusNotEnqueued = 0, MTLCommandBufferStatusEnqueued = 1, MTLCommandBufferStatusCommitted = 2,
    MTLCommandBufferStatusScheduled = 3, MTLCommandBufferStatusCompleted = 4, MTLCommandBufferStatusError = 5
} MTLCommandBufferStatus;
typedef enum MTLCommandBufferError : NSUInteger {
    MTLCommandBufferErrorInternal = 1, MTLCommandBufferErrorTimeout = 2, MTLCommandBufferErrorPageFault = 3,
    MTLCommandBufferErrorAccessRevoked = 4, MTLCommandBufferErrorOutOfMemory = 8, MTLCommandBufferErrorDeviceRemoved = 11
} MTLCommandBufferError;
typedef enum MTLResourceOptions : NSUInteger {
    MTLResourceStorageModeShared = 0 << 4, MTLResourceStorageModePrivate = 2 << 4
} MTLResourceOptions;
typedef struct {NSUInteger width, height, depth;} MTLSize;
extern NSString *const MTLCommandBufferErrorDomain;
@protocol MTLDevice, MTLCommandQueue, MTLCommandBuffer, MTLBuffer, MTLBlitCommandEncoder, MTLComputeCommandEncoder,
    MTLComputePipelineState, MTLLibrary, MTLFunction;
@class MTLCompileOptions;
typedef void (^MTLCommandBufferHandler)(id<MTLCommandBuffer>);
@protocol MTLDevice <NSObject>
@property(readonly) NSString *name;
@property(readonly) uint64_t registryID;
@property(readonly, getter=isLowPower) BOOL lowPower;
@property(readonly, getter=isHeadless) BOOL headless;
@property(readonly, getter=isRemovable) BOOL removable;
@property(readonly) BOOL hasUnifiedMemory;
@property(readonly) uint64_t recommendedMaxWorkingSetSize;
@property(readonly) NSUInteger currentAllocatedSize;
@property(readonly) NSUInteger maxBufferLength;
- (id<MTLCommandQueue>)newCommandQueueWithMaxCommandBufferCount:(NSUInteger)n;
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)n options:(MTLResourceOptions)o;
- (id<MTLBuffer>)newBufferWithBytesNoCopy:(void *)p length:(NSUInteger)n options:(MTLResourceOptions)o
    deallocator:(void (^)(void *, NSUInteger))d;
- (id<MTLLibrary>)newLibraryWithSource:(NSString *)s options:(MTLCompileOptions *)o error:(NSError **)e;
- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)f error:(NSError **)e;
@end
@protocol MTLLibrary <NSObject>
- (id<MTLFunction>)newFunctionWithName:(NSString *)n;
@end
@protocol MTLFunction <NSObject>
@end
@protocol MTLComputePipelineState <NSObject>
@property(readonly) NSUInteger maxTotalThreadsPerThreadgroup;
@end
@protocol MTLCommandQueue <NSObject>
- (id<MTLCommandBuffer>)commandBuffer;
@end
@protocol MTLCommandBuffer <NSObject>
@property(readonly) id<MTLDevice> device;
@property(readonly) MTLCommandBufferStatus status;
@property(readonly) NSError *error;
@property(readonly) CFTimeInterval GPUStartTime;
@property(readonly) CFTimeInterval GPUEndTime;
- (id<MTLBlitCommandEncoder>)blitCommandEncoder;
- (id<MTLComputeCommandEncoder>)computeCommandEncoder;
- (void)addCompletedHandler:(MTLCommandBufferHandler)h;
- (void)commit;
@end
@protocol MTLBuffer <NSObject>
- (void *)contents;
@end
@protocol MTLBlitCommandEncoder <NSObject>
- (void)copyFromBuffer:(id<MTLBuffer>)a sourceOffset:(NSUInteger)i toBuffer:(id<MTLBuffer>)b
    destinationOffset:(NSUInteger)j size:(NSUInteger)n;
- (void)endEncoding;
@end
@protocol MTLComputeCommandEncoder <NSObject>
- (void)setComputePipelineState:(id<MTLComputePipelineState>)p;
- (void)setBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i;
- (void)dispatchThreads:(MTLSize)n threadsPerThreadgroup:(MTLSize)g;
- (void)endEncoding;
@end
extern NSArray<id<MTLDevice>> *MTLCopyAllDevices(void) __attribute__((ns_returns_retained));
#endif
