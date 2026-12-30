/* Relevance by time since the last act of the user, in whole numbers. */
#include "aios/session.h"

/* 2^(-i/32) in units of 2^-32. Between two of them a straight line, which is above the curve
   by less than one part in 17000. */
static const uint64_t steps[33]={
    UINT64_C(4294967296),UINT64_C(4202935003),UINT64_C(4112874773),UINT64_C(4024744348),UINT64_C(3938502376),
    UINT64_C(3854108391),UINT64_C(3771522796),UINT64_C(3690706840),UINT64_C(3611622603),UINT64_C(3534232978),
    UINT64_C(3458501653),UINT64_C(3384393094),UINT64_C(3311872529),UINT64_C(3240905930),UINT64_C(3171459999),
    UINT64_C(3103502151),UINT64_C(3037000500),UINT64_C(2971923842),UINT64_C(2908241642),UINT64_C(2845924021),
    UINT64_C(2784941738),UINT64_C(2725266179),UINT64_C(2666869345),UINT64_C(2609723834),UINT64_C(2553802834),
    UINT64_C(2499080105),UINT64_C(2445529972),UINT64_C(2393127307),UINT64_C(2341847524),UINT64_C(2291666561),
    UINT64_C(2242560872),UINT64_C(2194507417),UINT64_C(2147483648)};

uint32_t aios_relevance_after(uint32_t initial,uint64_t elapsed,uint64_t half) {
    if(!half)return 0;
    if(initial>AIOS_RELEVANCE_ONE)initial=AIOS_RELEVANCE_ONE;
    uint64_t halvings=elapsed/half,rest=elapsed%half;
    if(halvings>=17)return 0;                  /* less than one unit */
    while(half>>31){half>>=1;rest>>=1;}
    /* rest <= half still: at the end of a halving this is its last step, not the next one. */
    uint64_t part=(rest<<32)/half;             /* of 2^32 */
    uint32_t i=(uint32_t)(part>>27);
    uint64_t at=steps[32];
    if(i<32)at=steps[i]-(((steps[i]-steps[i+1])*(part&((UINT64_C(1)<<27)-1)))>>27);
    return (uint32_t)((initial*at)>>32>>halvings);
}
