/* Only what darwin_inventory.c uses, written from Apple's documentation, so that a compiler
   without an SDK can read that file. That it reads it says nothing about a Mac. */
#ifndef STUB_COREFOUNDATION_H
#define STUB_COREFOUNDATION_H
#include <stddef.h>
#include <stdint.h>
typedef const void *CFTypeRef;typedef const struct __CFAllocator *CFAllocatorRef;typedef const struct __CFString *CFStringRef;
typedef const struct __CFNumber *CFNumberRef;typedef const struct __CFData *CFDataRef;typedef struct __CFDictionary *CFMutableDictionaryRef;
typedef const struct __CFDictionary *CFDictionaryRef;
typedef signed long CFIndex;typedef unsigned long CFTypeID;typedef unsigned char Boolean;typedef uint32_t CFStringEncoding;typedef CFIndex CFNumberType;
enum {kCFNumberSInt64Type=4};
#define kCFStringEncodingUTF8 0x08000100u
extern const CFAllocatorRef kCFAllocatorDefault;
CFStringRef __CFStringMakeConstantString(const char *);
#define CFSTR(s) __CFStringMakeConstantString("" s "")
CFTypeID CFGetTypeID(CFTypeRef);CFTypeID CFNumberGetTypeID(void);CFTypeID CFDataGetTypeID(void);CFTypeID CFStringGetTypeID(void);
Boolean CFNumberGetValue(CFNumberRef,CFNumberType,void *);CFIndex CFDataGetLength(CFDataRef);const uint8_t *CFDataGetBytePtr(CFDataRef);
Boolean CFStringGetCString(CFStringRef,char *,CFIndex,CFStringEncoding);void CFRelease(CFTypeRef);
#endif
