/* lm: the SDK's log manager. The game's log lines (NN_LOG and friends) end up in penguin.log. */
#include "core/log.h"
#include "hos/ipc.h"
#include "hos/memory.h"

#include <stdio.h>
#include <string.h>

static uint32_t uleb(const uint8_t *p, uint32_t n, uint32_t *pos)
{
    uint32_t v = 0;
    for (int sh = 0; *pos < n && sh < 32; sh += 7) {
        uint8_t b = p[(*pos)++];
        v |= (uint32_t)(b & 0x7F) << sh;
        if (!(b & 0x80))
            break;
    }
    return v;
}

/* A log packet: a 0x18-byte header, then chunks of (key, size, data). Key 2 is the text. */
static void print_packet(const uint8_t *p, uint32_t n)
{
    char text[1024] = "", file[160] = "", func[160] = "";
    uint32_t pos = 0x18, line = 0;
    if (n < 0x18)
        return;
    while (pos < n) {
        uint32_t key = uleb(p, n, &pos), size = uleb(p, n, &pos);
        if (size > n - pos)
            break;
        if (key == 2) {
            size_t len = strlen(text), add = size < sizeof text - 1 - len ? size : sizeof text - 1 - len;
            memcpy(text + len, p + pos, add);
            text[len + add] = 0;
        } else if (key == 3 && size >= 4) {
            memcpy(&line, p + pos, 4);
        } else if (key == 4 || key == 5) {
            char *dst = key == 4 ? file : func;
            uint32_t len = size < 159 ? size : 159;
            memcpy(dst, p + pos, len);
            dst[len] = 0;
        }
        pos += size;
    }
    for (size_t len = strlen(text); len && (text[len - 1] == '\n' || text[len - 1] == '\r');)
        text[--len] = 0;
    if (text[0])
        LOGI(SUB_HOS, "game log: %s%s%s", text, func[0] ? "  @" : "", func);
}

static uint32_t logger_handle(hos_object *self, ipc_req *r)
{
    (void)self;
    switch (r->cmd) {
    case 0: {   /* Log */
        const ipc_buffer *b = r->na ? &r->a[0] : r->nx ? &r->x[0] : NULL;
        if (b && b->size && mem_ok(b->addr, b->size, MEM_R))
            print_packet(mem_ptr(b->addr), b->size);
        return 0;
    }
    case 1:     /* SetDestination */
        return 0;
    default:
        return ipc_unwritten(r);
    }
}

static uint32_t lm_handle(hos_object *self, ipc_req *r)
{
    (void)self;
    switch (r->cmd) {
    case 0:   /* OpenLogger */
        ipc_out_object(r, ipc_object_new("lm::ILogger", logger_handle, NULL));
        return 0;
    default:
        return ipc_unwritten(r);
    }
}

hos_object *service_lm(struct kernel *k, const char *name)
{
    (void)k;
    (void)name;
    return ipc_object_new("lm", lm_handle, NULL);
}
