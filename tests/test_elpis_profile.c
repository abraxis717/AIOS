/* The published contract as data: how it is started, where it can run, and the bytes of the
   two questions. The bytes below were written by hand from the published description of both
   protocols. No process, and nothing of Elpis. */
#include "../src/integration/elpis/elpis_profile.h"
#include "support/aios_test.h"
#include <string.h>

static void test_start(void) {
    elpis_profile p;elpis_finding f[ELPIS_CONTRACT];
    CHECK(elpis_profile_fill(&p,"/opt/elpis/elpis_cognitive_host",512*MIB,7)==AIOS_OK);
    CHECK(!strcmp(p.spec.ready_line,"GUARD_ARMED=PASS ABI=7") && p.spec.declared_bytes==64*MIB && p.spec.reserve_bytes==512*MIB);
    CHECK(elpis_contract_check(&p.spec,&p.launch,AIOS_CONTAIN_REQUIRED,f)==AIOS_OK);
    for(unsigned i=0;i<ELPIS_CONTRACT;i++)CHECK(f[i].verdict==ELPIS_MET && f[i].requirement && strstr(f[i].source,"."));
    CHECK(elpis_profile_fill(&p,"/x",512*MIB,1234)==AIOS_OK && !strcmp(p.spec.ready_line,"GUARD_ARMED=PASS ABI=1234"));
    CHECK(elpis_profile_fill(&p,"/x",128*MIB,5)==AIOS_OK && elpis_profile_fill(&p,"/x",4096*MIB,5)==AIOS_OK);
    CHECK(elpis_profile_fill(&p,"/x",128*MIB-1,5)==AIOS_INVALID && elpis_profile_fill(&p,"/x",4096*MIB+1,5)==AIOS_INVALID);
    CHECK(elpis_profile_fill(&p,"x",512*MIB,5)==AIOS_INVALID && elpis_profile_fill(&p,NULL,512*MIB,5)==AIOS_INVALID);
    CHECK(elpis_profile_fill(&p,"/x",512*MIB,4)==AIOS_INVALID && elpis_profile_fill(NULL,"/x",512*MIB,5)==AIOS_INVALID);
    /* Each requirement notices what it is about, and only that. */
    static const char *const two[]={"elpis_cognitive_host","--help",NULL};
    for(int what=0;what<16;what++) {
        uint32_t containment=AIOS_CONTAIN_REQUIRED,wrong=0;
        CHECK(elpis_profile_fill(&p,"/x",512*MIB,5)==AIOS_OK);
        switch(what) {
            case 0:p.launch.arguments=two;break;
            case 1:p.launch.link[1]=p.launch.link[0];break;
            case 2:p.launch.link[0].input=5;p.launch.link[0].output=6;p.launch.link[1].input=3;p.launch.link[1].output=4;break;
            case 3:p.launch.flags=0;break;
            case 4:p.spec.link[0].payload_max=2309;break;
            case 5:p.spec.link[1].payload_max=127;break;
            case 6:p.spec.link[0].payload_min=33;break;
            case 7:containment=AIOS_CONTAIN_NONE;break;          /* neither a limit nor a limit of swap */
            case 8:p.spec.ceiling_bytes=127*MIB;break;
            case 9:p.spec.reserve_bytes=p.spec.ceiling_bytes=4097*MIB;break;
            case 10:p.spec.tasks=0;break;
            case 11:p.launch.address_bytes=256*MIB;break;
            case 12:p.spec.ready=AIOS_READY_AT_ONCE;break;
            case 13:p.spec.ready_line="GUARD_ARMED=PASS ABI=";break;
            case 14:p.spec.stop=AIOS_STOP_BY_SIGNAL;break;
            case 15:p.spec.links=1;break;
        }
        CHECK(elpis_contract_check(&p.spec,&p.launch,containment,f)==AIOS_REFUSED);
        for(unsigned i=0;i<ELPIS_CONTRACT;i++)wrong+=f[i].verdict!=ELPIS_MET;
        CHECK(wrong==(what==7 || what==15?2u:1u));
    }
}
static void test_host(void) {
    const elpis_host_facts good={1,1,1,1,1,1,0,5,1,1,4096};
    elpis_finding f[ELPIS_PREREQUISITES];
    CHECK(elpis_host_check(&good,f)==AIOS_OK);
    for(unsigned i=0;i<ELPIS_PREREQUISITES;i++) {
        /* All of them are int, in the order of the findings. */
        elpis_host_facts h=good;int bad=i==6?1:i==7?4:i==10?2311:0;
        _Static_assert(sizeof(h)==ELPIS_PREREQUISITES*sizeof(int),"one fact for each finding");
        memcpy((char*)&h+i*sizeof(int),&bad,sizeof(int));
        CHECK(elpis_host_check(&h,f)==AIOS_REFUSED);
        for(unsigned j=0;j<ELPIS_PREREQUISITES;j++)CHECK(f[j].verdict==(j==i?ELPIS_NOT_MET:ELPIS_MET));
        bad=-1;memcpy((char*)&h+i*sizeof(int),&bad,sizeof(int));
        CHECK(elpis_host_check(&h,f)==AIOS_REFUSED && f[i].verdict==ELPIS_NOT_KNOWN);
    }
    CHECK(elpis_host_check(NULL,f)==AIOS_INVALID);
}

static const uint8_t inspect_request[32]={
    'E','L','Q','1',1,0,1,0,0,0,0,0,0,0,0,0,  0x34,0x12,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
static const uint8_t status_request[24]={
    'E','L','O','1',1,0,1,0,  0x34,0x12,0,0,0,0,0,0,  0,0,0,0,0,0,0,0};
#define FOUR(x) x,x,x,x
#define COORDINATE FOUR(0xa1),FOUR(0xa1),FOUR(0xa1),FOUR(0xa1),FOUR(0xa1),FOUR(0xa1),FOUR(0xa1),FOUR(0xa1), \
    7,0,0,0,0,0,0,0,  3,0,0,0,0,0,0,1, \
    FOUR(0xb2),FOUR(0xb2),FOUR(0xb2),FOUR(0xb2),FOUR(0xb2),FOUR(0xb2),FOUR(0xb2),FOUR(0xb2), \
    9,0,0,0,0,0,0,0,  8,7,6,5,4,3,2,1
static const uint8_t inspect_reply[160]={
    'E','L','R','1',1,0,1,0,128,0,0,0,0,0,0,0,  0x34,0x12,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    COORDINATE,  16,0,0,0,  5,1,0,0,  4,0,0,0,  2,0,0,0,  0,0,0,4,0,0,0,0,  0,0,0,0,0,0,0,0};
static const uint8_t status_reply[128]={
    'E','O','R','1',1,0,1,0,0,0,0,0,0,0,0,0,  0x34,0x12,0,0,0,0,0,0,  6,0,0,0,0,0,0,0,  COORDINATE};
static int a_coordinate(const elpis_coordinate *c) {
    uint8_t a[32],b[32];memset(a,0xa1,32);memset(b,0xb2,32);
    return !memcmp(c->session,a,32) && !memcmp(c->state_root,b,32) && c->instance==7 && c->generation==UINT64_C(0x0100000000000003) &&
        c->store_instance==9 && c->revision==UINT64_C(0x0102030405060708);
}
static int nothing(const void *p,size_t n){const uint8_t *b=p;while(n--)if(*b++)return 0;return 1;}

static void test_bytes(void) {
    uint8_t b[200];elpis_inspection i;elpis_status s;
    elpis_inspect_encode(0x1234,b);CHECK(!memcmp(b,inspect_request,32));
    elpis_status_encode(0x1234,b);CHECK(!memcmp(b,status_request,24));
    CHECK(elpis_inspect_decode(0x1234,inspect_reply,160,&i)==AIOS_OK && !i.status && a_coordinate(&i.at));
    CHECK(i.physical==16 && i.adaptive==261 && i.records==4 && i.links==2 && i.payload_bytes==64*MIB);
    CHECK(elpis_status_decode(0x1234,status_reply,128,&s)==AIOS_OK && !s.status && !s.detail && s.pending==6 && a_coordinate(&s.at));
    /* Whatever is fixed may not be different, in any bit. */
    for(unsigned at=0;at<160;at++)for(unsigned bit=0;bit<8;bit++) {
        memcpy(b,inspect_reply,160);b[at]^=(uint8_t)(1u<<bit);
        const int fixed=at<32 || at>=152;
        CHECK(elpis_inspect_decode(0x1234,b,160,&i)==(fixed?AIOS_LOST:AIOS_OK) && (!fixed || nothing(&i,sizeof(i))));
    }
    for(unsigned at=0;at<128;at++)for(unsigned bit=0;bit<8;bit++) {
        memcpy(b,status_reply,128);b[at]^=(uint8_t)(1u<<bit);
        const int fixed=at<12 || (at>=16 && at<24);
        CHECK(elpis_status_decode(0x1234,b,128,&s)==(fixed?AIOS_LOST:AIOS_OK) && (!fixed || nothing(&s,sizeof(s))));
    }
    for(uint32_t n=0;n<200;n++) {
        memset(b,0,sizeof(b));memcpy(b,inspect_reply,160);
        CHECK(elpis_inspect_decode(0x1234,b,n,&i)==(n==160?AIOS_OK:AIOS_LOST));
        memcpy(b,status_reply,128);
        CHECK(elpis_status_decode(0x1234,b,n,&s)==(n==128?AIOS_OK:AIOS_LOST));
    }
    /* A refusal has no payload, and 1 is an answer to a proposal, which cannot be asked here. */
    memcpy(b,inspect_reply,32);b[8]=0;
    for(uint32_t status=0;status<12;status++) {
        b[12]=(uint8_t)status;
        const int valid=status>=2 && status<=7;
        CHECK(elpis_inspect_decode(0x1234,b,32,&i)==(valid?AIOS_OK:AIOS_LOST) && i.status==(valid?status:0));
    }
    memcpy(b,status_reply,128);b[8]=6;
    CHECK(elpis_status_decode(0x1234,b,128,&s)==AIOS_LOST);          /* unavailable, but with a coordinate */
    memset(b+32,0,96);
    CHECK(elpis_status_decode(0x1234,b,128,&s)==AIOS_OK && s.status==6 && s.pending==6);
    CHECK(elpis_inspect_decode(0,inspect_reply,160,&i)==AIOS_INVALID && elpis_inspect_decode(1,inspect_reply,160,&i)==AIOS_LOST);
    CHECK(elpis_status_decode(0,status_reply,128,&s)==AIOS_INVALID && elpis_status_decode(1,NULL,128,&s)==AIOS_INVALID);
}
int main(void) {
    test_start();
    test_host();
    test_bytes();
    SUITE_END("elpis_profile");
    return 0;
}
