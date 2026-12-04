/* Helpers shared by the services. */
#ifndef PEN_HOS_SERVICES_COMMON_H
#define PEN_HOS_SERVICES_COMMON_H

#include "hos/ipc.h"
#include "hos/kernel.h"
#include "hos/memory.h"

#include <string.h>

/* nn::settings::LanguageCode for an nn::settings::Language value: the BCP 47 tag packed in a u64. */
static inline uint64_t language_code(uint32_t lang)
{
    static const char *const tags[] = {"ja", "en-US", "fr", "de", "it", "es", "zh-CN", "ko", "nl", "pt",
                                       "ru", "zh-TW", "en-GB", "fr-CA", "es-419", "zh-Hans", "zh-Hant", "pt-BR"};
    uint64_t v = 0;
    memcpy(&v, tags[lang < 18 ? lang : 1], strlen(tags[lang < 18 ? lang : 1]));
    return v;
}

/* A child interface with no state. */
static inline void out_iface(ipc_req *r, const char *name, uint32_t (*handle)(hos_object *, ipc_req *))
{
    ipc_out_object(r, ipc_object_new(name, handle, NULL));
}

/* Writes n bytes to a guest output buffer (B or C), clipped to its size. Returns bytes written. */
static inline uint32_t buf_write(const ipc_buffer *b, const void *p, uint32_t n)
{
    if (n > b->size) n = b->size;
    if (!n || !mem_ok(b->addr, n, MEM_W)) return 0;
    memcpy(mem_ptr(b->addr), p, n);
    return n;
}

/* The output buffer of a command: B if given, else the first C (pointer) buffer. An "auto-select"
   buffer (type 0x22) comes as both, the unused one empty: Prinny 1's IStorageAccessor::Read sends an
   empty B and the real C, so a non-empty B wins, then C. */
static inline const ipc_buffer *out_buf(const ipc_req *r)
{
    return r->nb && r->b[0].size ? &r->b[0] : r->nc ? &r->c[0] : r->nb ? &r->b[0] : NULL;
}

/* The input buffer: A if given, else X. */
static inline const ipc_buffer *in_buf(const ipc_req *r)
{
    return r->na && r->a[0].size ? &r->a[0] : r->nx ? &r->x[0] : r->na ? &r->a[0] : NULL;
}

#endif
