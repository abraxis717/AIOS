/* The part of Foundation that AIOS uses, declared anew so that a compiler without Apple's
 * SDK can read the Objective-C here. NOT Apple's header: a file that compiles against this
 * is grammatical and consistent with these lines, and nothing more is shown by it. */
#ifndef STUB_FOUNDATION_H
#define STUB_FOUNDATION_H
#include <stddef.h>
#include <stdint.h>
typedef signed char BOOL;
#define YES ((BOOL)1)
#define NO ((BOOL)0)
#ifndef nil
#define nil ((id)0)
#endif
typedef unsigned long NSUInteger;
typedef long NSInteger;
typedef double CFTimeInterval;
@class NSString, NSError;
@protocol NSObject
- (BOOL)isKindOfClass:(Class)c;
@end
__attribute__((objc_root_class)) @interface NSObject <NSObject>
+ (instancetype)new;
@end
@interface NSString : NSObject
+ (instancetype)stringWithUTF8String:(const char *)s;
- (BOOL)isEqualToString:(NSString *)other;
@property(readonly) const char *UTF8String;
@end
@interface NSConstantString : NSString
@end
@interface NSError : NSObject
@property(readonly) NSInteger code;
@property(readonly, copy) NSString *domain;
@property(readonly, copy) NSString *localizedDescription;
@end
typedef struct {unsigned long state; id __unsafe_unretained *itemsPtr; unsigned long *mutationsPtr; unsigned long extra[5];} NSFastEnumerationState;
@interface NSArray<__covariant T> : NSObject
- (NSUInteger)countByEnumeratingWithState:(NSFastEnumerationState *)state objects:(id __unsafe_unretained *)objects count:(NSUInteger)n;
@property(readonly) NSUInteger count;
@end
#endif
