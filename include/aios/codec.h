/* Compression of bytes in memory, for session state (aios/session.h).
 *
 * A codec is a few functions and a fixed amount of scratch memory. The one that comes with
 * the library writes the block format of LZ4, without that library: data of either can be
 * read by the other. Others are the application's choice. */
#ifndef AIOS_CODEC_H
#define AIOS_CODEC_H
#include "aios/api.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    uint32_t size;                     /* sizeof(aios_codec) */
    uint32_t reserved;
    const char *name;
    void *context;
    uint64_t scratch_bytes;            /* needed while compressing; aligned as by malloc */
    /* At most capacity bytes. AIOS_REFUSED: they are not enough, which is normal for what
     * cannot be compressed. */
    int (*compress)(void *context,const void *from,uint64_t bytes,void *to,uint64_t capacity,void *scratch,uint64_t *done);
    /* Exactly size bytes. AIOS_INVALID: that is not in there. Reads and writes nothing
     * outside, whatever the data are. */
    int (*expand)(void *context,const void *from,uint64_t bytes,void *to,uint64_t size);
    /* Whether it would expand to this, without memory for that. NULL: it is expanded to find
     * out, which needs that memory. AIOS_OK, or AIOS_INVALID. */
    int (*verify)(void *context,const void *from,uint64_t bytes,const void *original,uint64_t size);
} aios_codec;
const aios_codec *aios_codec_builtin(void);
#ifdef __cplusplus
}
#endif
#endif
