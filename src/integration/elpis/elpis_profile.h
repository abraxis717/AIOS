/* What the published Elpis cognitive host asks of whoever starts it, as data and checks.
 *
 * Optional: not part of libaios, needs nothing of Elpis, and nothing in AIOS needs it. It is
 * derived from the published source at the commit below, read and not copied; where this file
 * and that source differ, the source is right. docs/elpis-compatibility.md has the matrix.
 *
 * It can ask two questions, INSPECT on the model lane and STATUS on the operator lane. There
 * is no function here for any other operation of either protocol, in particular none that
 * proposes, approves or rejects: that authority is neither AIOS's nor this profile's. Nothing
 * is repeated and no lane is opened again.
 *
 * That these checks pass says that AIOS can meet the contract as it is written. It does not
 * say that Elpis has run under AIOS. It has not. */
#ifndef AIOS_ELPIS_PROFILE_H
#define AIOS_ELPIS_PROFILE_H
#include "aios/process.h"

#define ELPIS_REPOSITORY "https://github.com/abraxis717/Elpis"
#define ELPIS_COMMIT "182064efd19c00eb79e3698d0c16583d532bb11a"
#define ELPIS_TREE "f5bc606cfc3b9d53098b832ec61c50fda07b994d"

enum {
    ELPIS_MODEL_LANE=0,ELPIS_OPERATOR_LANE=1,ELPIS_LANES=2,
    ELPIS_FRAME_MAX=2308,ELPIS_PACKET_MAX=2312,      /* without and with the length before it */
    ELPIS_REQUESTS=4096,                             /* in the life of a host, on each lane */
    ELPIS_POLL_MS=100,ELPIS_TICKS=65536,             /* its life ends after so many rounds */
    ELPIS_LANDLOCK_ABI=5,
    ELPIS_GUARD_EXIT=125,
    ELPIS_INSPECT_REQUEST=32,ELPIS_INSPECT_REPLY=160,ELPIS_INSPECT_ERROR=32,
    ELPIS_STATUS_REQUEST=24,ELPIS_STATUS_REPLY=128
};
#define ELPIS_CEILING_MIN (UINT64_C(128)<<20)
#define ELPIS_CEILING_MAX (UINT64_C(4)<<30)
#define ELPIS_RESIDENCY_MAX (UINT64_C(64)<<20)       /* its application payload: not its memory use */
#define ELPIS_ARMED "GUARD_ARMED=PASS ABI="          /* and the Landlock version of the kernel */
#define ELPIS_CLOSED "HOST_LOOP_CLOSE=PASS"

/* --- how to start it ------------------------------------------------------------------ */
typedef struct {
    aios_workload_spec spec;
    aios_launch launch;
    const char *arguments[2];
    char ready_line[sizeof(ELPIS_ARMED)+12];
} elpis_profile;                       /* points into itself: do not copy it */
/* program: absolute path, chosen by the operator; it is not looked for or looked at.
 * ceiling: of everything it may use. landlock_abi: what this kernel has. */
int elpis_profile_fill(elpis_profile *,const char *program,uint64_t ceiling,int landlock_abi);

typedef enum {ELPIS_MET=0,ELPIS_NOT_MET=1,ELPIS_NOT_KNOWN=2} elpis_verdict;
typedef struct {
    const char *requirement;           /* in a few words */
    const char *source;                /* file and function of the published source */
    elpis_verdict verdict;
} elpis_finding;
#define ELPIS_CONTRACT 10u
#define ELPIS_PREREQUISITES 11u
/* A way to start it against the contract. AIOS_OK: every requirement is met. AIOS_REFUSED:
 * at least one is not. */
int elpis_contract_check(const aios_workload_spec *,const aios_launch *,uint32_t containment,
                         elpis_finding out[ELPIS_CONTRACT]);

/* --- where it can run ------------------------------------------------------------------ */
typedef struct {                       /* -1: could not be found out */
    int linux_x86_64;
    int ordinary_user;                 /* not the superuser, effective ids are the real ones */
    int no_capabilities;               /* effective and permitted */
    int only_cgroup2;                  /* one line in /proc/self/cgroup */
    int group_memory,group_swap;       /* the delegated group can limit both */
    int swaps;                         /* active swap devices of the whole machine */
    int landlock_abi;                  /* 0: none */
    int seccomp;
    int close_range;
    int pipe_buf;
} elpis_host_facts;
/* Reads them, on Linux, and changes nothing. group may be NULL. */
int elpis_host_look(const char *group,elpis_host_facts *);
/* AIOS_OK: a host could be started here. AIOS_REFUSED: not, or not known. */
int elpis_host_check(const elpis_host_facts *,elpis_finding out[ELPIS_PREREQUISITES]);

/* --- two questions --------------------------------------------------------------------- */
typedef struct {
    uint8_t session[32];uint64_t instance,generation;
    uint8_t state_root[32];uint64_t store_instance,revision;
} elpis_coordinate;
typedef struct {
    uint32_t status;                   /* 0: the rest is valid. 2 invalid, 3 stale, 4 refused, 5 busy, 6 limit, 7 unavailable */
    elpis_coordinate at;
    uint32_t physical,adaptive,records,links;
    uint64_t payload_bytes;
} elpis_inspection;
typedef struct {
    uint32_t status,detail;            /* 0: the coordinate is valid. 6: unavailable */
    uint64_t pending;                  /* a proposal that waits for its owner, or 0. For information */
    elpis_coordinate at;
} elpis_status;
/* The bytes alone. Decoding compares everything that is fixed, and the number with the one
 * that was asked: AIOS_LOST if anything is different, and *out is zero then. */
void elpis_inspect_encode(uint64_t number,uint8_t out[ELPIS_INSPECT_REQUEST]);
int elpis_inspect_decode(uint64_t number,const uint8_t *,uint32_t bytes,elpis_inspection *out);
void elpis_status_encode(uint64_t number,uint8_t out[ELPIS_STATUS_REQUEST]);
int elpis_status_decode(uint64_t number,const uint8_t *,uint32_t bytes,elpis_status *out);

/* One lane of a running workload. All zero at first. Requests are numbered from 1 without a
 * gap, one at a time. */
typedef struct {uint64_t asked,answered;int over;} elpis_lane;
/* As aios_workload_send: the number is used up only if this is AIOS_OK. AIOS_BUSY: the one
 * before has not been answered. AIOS_LOST: the lane is over, for good. AIOS_REFUSED: also
 * after ELPIS_REQUESTS of them. */
int elpis_ask(aios_workloads *,aios_workload,uint32_t lane,elpis_lane *,uint64_t answer_ns);
/* As aios_workload_receive, each on its lane. An answer that is wrong in any way ends the lane. */
int elpis_hear_inspection(aios_workloads *,aios_workload,elpis_lane *,elpis_inspection *);
int elpis_hear_status(aios_workloads *,aios_workload,elpis_lane *,elpis_status *);
#endif
