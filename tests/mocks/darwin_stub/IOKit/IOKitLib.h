/* As CoreFoundation.h beside it. */
#ifndef STUB_IOKITLIB_H
#define STUB_IOKITLIB_H
#include <CoreFoundation/CoreFoundation.h>
typedef int kern_return_t;typedef unsigned int mach_port_t;typedef mach_port_t io_object_t;typedef io_object_t io_registry_entry_t;typedef io_object_t io_iterator_t;typedef io_object_t io_service_t;
typedef char io_name_t[128];typedef int boolean_t;typedef uint32_t IOOptionBits;
#define KERN_SUCCESS 0
#define MACH_PORT_NULL 0
#define kIOServicePlane "IOService"
enum {kIORegistryIterateRecursively=1};
CFTypeRef IORegistryEntryCreateCFProperty(io_registry_entry_t,CFStringRef,CFAllocatorRef,IOOptionBits);
kern_return_t IOObjectRetain(io_object_t);kern_return_t IOObjectRelease(io_object_t);boolean_t IOObjectConformsTo(io_object_t,const char *);kern_return_t IOObjectGetClass(io_object_t,io_name_t);
kern_return_t IORegistryEntryGetParentEntry(io_registry_entry_t,const char *,io_registry_entry_t *);kern_return_t IORegistryEntryGetChildEntry(io_registry_entry_t,const char *,io_registry_entry_t *);
kern_return_t IORegistryEntryGetRegistryEntryID(io_registry_entry_t,uint64_t *);kern_return_t IORegistryEntryGetName(io_registry_entry_t,io_name_t);
kern_return_t IORegistryEntryCreateIterator(io_registry_entry_t,const char *,IOOptionBits,io_iterator_t *);
io_object_t IOIteratorNext(io_iterator_t);boolean_t IOIteratorIsValid(io_iterator_t);
CFMutableDictionaryRef IOServiceMatching(const char *);kern_return_t IOServiceGetMatchingServices(mach_port_t,CFDictionaryRef,io_iterator_t *);
#endif
