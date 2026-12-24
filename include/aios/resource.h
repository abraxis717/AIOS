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
    uint64_t resource_bytes;       /* sealed or being built, each counted once */
    uint32_t resources,references,peak_resources,peak_references,pins;
} aios_directory_stats;
int aios_directory_get_stats(aios_directory *,aios_directory_stats *);
/* AIOS_BUSY while a resource, a reference or an exchange exists. */
int aios_directory_destroy(aios_directory *);
#ifdef __cplusplus
}
#endif
#endif
