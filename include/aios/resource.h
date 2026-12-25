/* Shared immutable resources: one allocation, any number of references.
 *
 *   create -> (write) -> seal -> acquire/release ... -> retire
 *
 * A resource is charged once, to the shared class of the ledger, however many
 * contexts refer to it. Its memory is freed when it has been retired and the
 * last reference is gone, never earlier.
 *
 * Immutability is a contract: after seal nobody writes, and references hand out
 * const pointers. With AIOS_RESOURCE_PROTECT the pages are also write-protected
 * by the host, so a stray write faults; that needs an adapter with protect. */
#ifndef AIOS_RESOURCE_H
#define AIOS_RESOURCE_H
#include "aios/memory.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct aios_directory aios_directory;
/* AIOS_STALE once destroyed, AIOS_FOREIGN if never issued by this directory. A
 * slot whose generations are exhausted is never reused. */
typedef struct {uint64_t directory_id;uint32_t slot,generation;} aios_resource;
/* One reference, released exactly once. rights is informative; the directory
 * keeps its own copy. */
typedef struct {uint64_t directory_id,serial;uint32_t slot,rights;} aios_reference;

typedef struct {
    uint32_t resources;            /* simultaneous resources, 1..2^20 */
    uint32_t references;           /* simultaneous references, 1..2^24 */
} aios_directory_config;
/* One directory per authority; needs its memory. */
int aios_directory_create(aios_memory *,const aios_directory_config *,aios_directory **);

#define AIOS_RIGHT_READ  1u        /* look at the data */
#define AIOS_RIGHT_SHARE 2u        /* pass references on */

#define AIOS_RESOURCE_PROTECT   1u /* write-protect the pages at seal */
/* Reachable only through its first reference and what is derived from it, and
 * retired by itself: destroyed when the last reference goes. */
#define AIOS_RESOURCE_TRANSIENT 2u
typedef struct {
    uint64_t type;                 /* chosen by the application; not interpreted */
    size_t bytes,alignment;        /* as for aios_memory_allocate */
    aios_drone owner;              /* generation 0: owned by the application */
    uint32_t flags;
    uint32_t public_rights;        /* what contexts other than the owner may acquire */
} aios_resource_spec;
/* Zeroed, writable and unreachable for others until sealed. Needs a current,
 * non-draining publication with room in the FMS budget. An owner cannot be
 * retired by aios_registry_retire while it owns resources. */
int aios_resource_create(aios_directory *,const aios_resource_spec *,
                         aios_resource *,void **writable);
/* caller: the owner, or NULL for the application, which may act on anything.
 * first (NULL if not wanted, required for a transient resource) receives a
 * reference with every right, held by the owner. */
int aios_resource_seal(aios_directory *,const aios_drone *caller,aios_resource,
                       aios_reference *first);
/* --- memory that belongs to somebody else ------------------------------------
 * A mapped file, a buffer of a driver or of another library: registered instead
 * of copied, and from then on a resource like any other. What differs:
 *
 * - The runtime never writes, frees, protects, discards or moves it. The owner
 *   keeps it readable and unchanged until release has been called, or, without
 *   release, until the resource is gone: when aios_resource_retire answers
 *   AIOS_OK, or afterwards aios_resource_describe answers AIOS_STALE.
 * - It is neither in the ledger nor in the FMS budget, because the runtime could
 *   not give it back; its effect on the host shows in the samples like everybody
 *   else's memory. It is counted in aios_external_stats and bounded there.
 * - Pins and references count as usual. AIOS_RESOURCE_PROTECT is not possible.
 *
 * release is called exactly once, by the thread that lets the last reference go or
 * retires the resource, with no lock held. It may call anything but the retirement
 * of a context that is being retired just then. */
typedef struct {
    const void *address;
    void (*release)(void *user,const void *address,size_t bytes);      /* may be NULL: borrowed */
    void *user;
} aios_external;
/* Sealed at once. first: as for aios_resource_seal. spec.alignment is checked against
 * the address (0: none asked for). Works at zero entitlement: it allocates nothing.
 * AIOS_REFUSED: over the limit for such memory. On anything but AIOS_OK the memory
 * is still the caller's business and release is not called. */
int aios_resource_adopt(aios_directory *,const aios_resource_spec *,const aios_external *,
                        aios_resource *,aios_reference *first);
typedef struct {
    uint64_t limit_bytes,bytes,peak_bytes;
    uint64_t adopted,released;             /* released: gone, whether release was called or not */
    uint64_t refusals;                     /* for the limit */
} aios_external_stats;
/* No limit to begin with. What is registered already stays. */
int aios_directory_limit_external(aios_directory *,uint64_t bytes);
int aios_directory_get_external_stats(aios_directory *,aios_external_stats *);

/* A new reference for holder (NULL: the application). AIOS_BUSY: not sealed yet,
 * or every reference is in use. AIOS_REFUSED: a right that is not granted, or
 * the resource is being retired. Allowed without entitlement: it allocates
 * nothing. */
int aios_resource_acquire(aios_directory *,aios_resource,const aios_drone *holder,
                          uint32_t rights,aios_reference *);
/* No new reference from now on. AIOS_OK: destroyed. AIOS_BUSY: destroyed later,
 * by the release of its last reference. An unsealed resource is abandoned. */
int aios_resource_retire(aios_directory *,const aios_drone *caller,aios_resource);
/* Gives a resource that is not being retired to another owner (NULL: the
 * application). References, those of the old owner included, are not affected. */
int aios_resource_transfer(aios_directory *,const aios_drone *caller,aios_resource,
                           const aios_drone *owner);

/* The holder must be the one the reference was issued to (NULL: the
 * application), otherwise AIOS_FOREIGN. AIOS_BUSY: pinned. */
int aios_reference_release(aios_directory *,const aios_drone *holder,aios_reference);
/* Another reference to the same resource, with rights that both this reference
 * and rights contain. Needs AIOS_RIGHT_SHARE; works after retire. */
int aios_reference_share(aios_directory *,const aios_drone *holder,aios_reference,
                         const aios_drone *receiver,uint32_t rights,aios_reference *);
/* Moves the reference instead: holder has none afterwards and its handle turns
 * stale, exactly when receiver gets the new one. Any refusal changes nothing.
 * Same conditions as share, and AIOS_BUSY if it is pinned. */
int aios_reference_transfer(aios_directory *,const aios_drone *holder,aios_reference,
                            const aios_drone *receiver,uint32_t rights,aios_reference *);
/* The pointer stays valid and the data unchanged until the reference is
 * released, so it may be kept and used without further calls. */
int aios_reference_data(aios_directory *,aios_reference,const void **data,size_t *bytes);
/* A pinned reference cannot be released and its holder cannot be retired, for
 * example while a callback uses the data. Pins nest. */
int aios_reference_pin(aios_directory *,aios_reference);
int aios_reference_unpin(aios_directory *,aios_reference);

typedef enum {
    AIOS_RESOURCE_BUILDING = 1, AIOS_RESOURCE_SEALED = 2, AIOS_RESOURCE_RETIRING = 3
} aios_resource_state;
typedef struct {
    uint64_t type,bytes;
    aios_drone owner;
    uint32_t state,flags,public_rights,references;
} aios_resource_info;
int aios_resource_describe(aios_directory *,aios_resource,aios_resource_info *);
/* What a reference received from somebody else refers to; check type before use. */
int aios_reference_describe(aios_directory *,aios_reference,aios_resource *,aios_resource_info *);

typedef struct {
    /* created = destroyed + resources; acquired = released + references. */
    uint64_t created,destroyed,acquired,released,refusals;
    uint64_t resource_bytes;       /* sealed or being built, each counted once; none adopted */
    uint32_t resources,references,peak_resources,peak_references,pins;
} aios_directory_stats;
int aios_directory_get_stats(aios_directory *,aios_directory_stats *);
/* AIOS_BUSY while a resource, a reference or an exchange exists. */
int aios_directory_destroy(aios_directory *);
#ifdef __cplusplus
}
#endif
#endif
