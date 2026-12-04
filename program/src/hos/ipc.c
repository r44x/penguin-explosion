#include "hos/ipc.h"

#include "core/log.h"
#include "hos/kernel.h"
#include "hos/memory.h"
#include "nx/storage.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CMIF_IN_MAGIC 0x49434653u    /* "SFCI" */
#define CMIF_OUT_MAGIC 0x4F434653u   /* "SFCO" */
#define DOMAIN_MAX 128
#define POINTER_BUFFER_SIZE 0x8000u

enum { HIPC_INVALID = 0, HIPC_CLOSE = 2, HIPC_REQUEST = 4, HIPC_CONTROL = 5, HIPC_REQUEST_CTX = 6, HIPC_CONTROL_CTX = 7 };

/* A domain: several objects behind one session. Clones of a domain session share it. */
typedef struct {
    int refs;
    hos_object *obj[DOMAIN_MAX];   /* object id n is obj[n - 1] */
} ipc_domain;

typedef struct {
    hos_object *obj;
    ipc_domain *domain;            /* NULL for a plain session */
} ipc_session;

/* ---- objects ---- */

hos_object *ipc_object_new(const char *name, uint32_t (*handle)(hos_object *, ipc_req *), void *state)
{
    hos_object *o = calloc(1, sizeof *o);
    if (!o)
        return NULL;
    o->name = name;
    o->handle = handle;
    o->state = state;
    o->refs = 1;
    return o;
}

void ipc_object_ref(hos_object *o)
{
    if (o)
        o->refs++;
}

void ipc_object_unref(hos_object *o)
{
    if (!o || --o->refs > 0)
        return;
    if (o->destroy)
        o->destroy(o);
    else
        free(o->state);
    free(o);
}

/* ---- request and response helpers ---- */

void ipc_out_bytes(ipc_req *r, const void *p, uint32_t n)
{
    if (r->out_size + n > sizeof r->out) {
        LOGE(SUB_IPC, "%s command %u: response too large", r->self->name, r->cmd);
        return;
    }
    memcpy(r->out + r->out_size, p, n);
    r->out_size += n;
}

void ipc_out_u32(ipc_req *r, uint32_t v) { ipc_out_bytes(r, &v, 4); }

void ipc_out_u64(ipc_req *r, uint64_t v)
{
    r->out_size = (r->out_size + 7) & ~7u;   /* 64-bit fields are 8-aligned in CMIF */
    ipc_out_bytes(r, &v, 8);
}

void ipc_out_object(ipc_req *r, hos_object *o)
{
    if (r->nout_objects < IPC_MAX_OBJECTS)
        r->out_objects[r->nout_objects++] = o;
}

void ipc_out_copy_handle(ipc_req *r, uint32_t h)
{
    if (r->nout_copy < IPC_MAX_HANDLES)
        r->out_copy[r->nout_copy++] = h;
}

void ipc_out_move_handle(ipc_req *r, uint32_t h)
{
    if (r->nout_move < IPC_MAX_HANDLES)
        r->out_move[r->nout_move++] = h;
}

uint32_t ipc_in_u32(const ipc_req *r, uint32_t off) { return off + 4 <= r->in_size ? rd32(r->in + off) : 0; }
uint64_t ipc_in_u64(const ipc_req *r, uint32_t off) { return off + 8 <= r->in_size ? rd64(r->in + off) : 0; }

uint32_t ipc_unwritten(ipc_req *r)
{
    kernel_stop(r->k, KS_UNWRITTEN, "%s command %u isn't written yet", r->self->name, r->cmd);
    r->stop = true;
    return 0xF601;   /* never seen by the game */
}

/* ---- sessions ---- */

uint32_t ipc_new_session(kernel *k, hos_object *o)
{
    ipc_session *s = calloc(1, sizeof *s);
    uint32_t h;
    if (!s) {
        ipc_object_unref(o);
        return 0;
    }
    s->obj = o;
    h = kernel_handle_new(k, KO_SESSION, s);
    if (!h)
        ipc_session_close(s);
    return h;
}

void ipc_session_close(void *session)
{
    ipc_session *s = session;
    if (s->domain && --s->domain->refs == 0) {
        for (int i = 0; i < DOMAIN_MAX; i++)
            ipc_object_unref(s->domain->obj[i]);
        free(s->domain);
    }
    ipc_object_unref(s->obj);
    free(s);
}

static uint32_t domain_add(ipc_session *s, hos_object *o)
{
    for (uint32_t i = 0; s->domain && i < DOMAIN_MAX; i++) {
        if (!s->domain->obj[i]) {
            s->domain->obj[i] = o;
            return i + 1;
        }
    }
    LOGE(SUB_IPC, "domain full");
    ipc_object_unref(o);
    return 0;
}

static hos_object *domain_get(ipc_session *s, uint32_t id)
{
    return s->domain && id >= 1 && id <= DOMAIN_MAX ? s->domain->obj[id - 1] : NULL;
}

/* A new session to the same object (and the same domain, if any). */
static uint32_t clone_session(kernel *k, ipc_session *s)
{
    uint32_t h;
    ipc_session *n;
    ipc_object_ref(s->obj);
    if (!(h = ipc_new_session(k, s->obj)))
        return 0;
    n = kernel_handle_get(k, h, KO_SESSION);
    if (s->domain) {
        n->domain = s->domain;
        n->domain->refs++;
    }
    return h;
}

/* ---- the service manager port ---- */

static uint32_t sm_handle(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    case 0:   /* RegisterClient (nn::sm::Initialize) */
        return 0;
    case 1: { /* GetServiceHandle */
        char name[9];
        hos_object *o;
        uint32_t h;
        memcpy(name, r->in, r->in_size >= 8 ? 8 : 0);
        name[r->in_size >= 8 ? 8 : 0] = 0;
        if ((o = services_open(r->k, name)) == NULL) {
            kernel_stop(r->k, KS_UNWRITTEN, "service '%s' isn't written yet", name);
            r->stop = true;
            return 0xE15;   /* nn::sm: service not registered */
        }
        if (!(h = ipc_new_session(r->k, o)))
            return 0xE15;
        LOGD(SUB_IPC, "sm: opened '%s'", name);
        ipc_out_move_handle(r, h);
        return 0;
    }
    default:
        (void)self;
        return ipc_unwritten(r);
    }
}

uint32_t ipc_connect_named_port(kernel *k, const char *name, uint32_t *handle)
{
    hos_object *o;
    if (strcmp(name, "sm:") != 0) {
        LOGW(SUB_IPC, "unknown named port '%s'", name);
        return RC_NOT_FOUND;
    }
    if (!(o = ipc_object_new("sm:", sm_handle, NULL)) || !(*handle = ipc_new_session(k, o)))
        return RC_OUT_OF_MEMORY;
    return RC_SUCCESS;
}

/* ---- message parsing and the response ---- */

typedef struct {
    uint32_t type, nx, na, nb, nw, data_words, c_mode;
    uint32_t data_off;     /* offset of the data words in TLS */
} hipc_header;

static void write_response(uint8_t *tls, kernel *k, ipc_session *s, ipc_req *r, uint32_t rc, bool domain)
{
    uint8_t msg[0x100];
    uint32_t p = 8, start, payload, ids[IPC_MAX_OBJECTS], nids = 0;
    memset(msg, 0, sizeof msg);
    /* objects: new sessions (normal) or new ids in the caller's domain */
    for (uint32_t i = 0; i < r->nout_objects; i++) {
        if (domain)
            ids[nids++] = domain_add(s, r->out_objects[i]);
        else
            ipc_out_move_handle(r, ipc_new_session(k, r->out_objects[i]));
    }
    if (r->nout_copy || r->nout_move) {
        memcpy(msg + p, &(uint32_t){(r->nout_copy << 1) | (r->nout_move << 5)}, 4);
        p += 4;
        for (uint32_t i = 0; i < r->nout_copy; i++, p += 4) memcpy(msg + p, &r->out_copy[i], 4);
        for (uint32_t i = 0; i < r->nout_move; i++, p += 4) memcpy(msg + p, &r->out_move[i], 4);
    }
    start = (p + 15) & ~15u;
    payload = start;
    if (domain) {
        memcpy(msg + payload, &nids, 4);
        payload += 16;
    }
    memcpy(msg + payload, &(uint32_t){CMIF_OUT_MAGIC}, 4);
    memcpy(msg + payload + 8, &rc, 4);
    payload += 16;
    if (payload + r->out_size + nids * 4 > sizeof msg) {
        LOGE(SUB_IPC, "%s command %u: response doesn't fit", r->self->name, r->cmd);
        r->out_size = 0;
    }
    memcpy(msg + payload, r->out, r->out_size);
    payload += r->out_size;
    memcpy(msg + payload, ids, nids * 4);
    payload += nids * 4;
    {
        uint32_t words = (payload - p + 3) / 4;
        uint32_t w1 = words | ((r->nout_copy || r->nout_move) ? 0x80000000u : 0);
        memcpy(msg + 4, &w1, 4);
    }
    memcpy(tls, msg, sizeof msg);
}

static void parse_buffers(const uint8_t *m, uint32_t *p, ipc_buffer *out, uint32_t n, uint32_t *count, bool x)
{
    for (uint32_t i = 0; i < n; i++) {
        ipc_buffer b;
        if (x) {
            uint32_t w0 = rd32(m + *p), w1 = rd32(m + *p + 4);
            b.size = w0 >> 16;
            b.addr = w1;
            *p += 8;
        } else {
            b.size = rd32(m + *p);
            b.addr = rd32(m + *p + 4);
            *p += 12;
        }
        if (i < IPC_MAX_BUF)
            out[(*count)++] = b;
    }
}

const char *ipc_session_name(kernel *k, uint32_t handle)
{
    ipc_session *s = kernel_handle_get(k, handle, KO_SESSION);
    return !s ? NULL : s->domain ? "a domain" : s->obj ? s->obj->name : "a session";
}

uint32_t ipc_send_sync_request(kernel *k, uint32_t handle, uint32_t tls_addr)
{
    ipc_session *s = kernel_handle_get(k, handle, KO_SESSION);
    uint8_t *tls, m[0x100];
    hipc_header h;
    ipc_req *r;
    uint32_t p = 8, w, rc, payload;
    bool domain = false;
    hos_object *target;
    if (!s)
        return RC_INVALID_HANDLE;
    if (!mem_ok(tls_addr, 0x100, MEM_R | MEM_W))
        return RC_INVALID_ADDRESS;
    tls = mem_ptr(tls_addr);
    memcpy(m, tls, sizeof m);
    r = calloc(1, sizeof *r);
    if (!r)
        return RC_OUT_OF_MEMORY;
    r->k = k;
    w = rd32(m);
    h.type = w & 0xFFFF;
    h.nx = (w >> 16) & 15;
    h.na = (w >> 20) & 15;
    h.nb = (w >> 24) & 15;
    h.nw = w >> 28;
    w = rd32(m + 4);
    h.data_words = w & 0x3FF;
    h.c_mode = (w >> 10) & 15;
    if (w >> 31) {
        uint32_t sp = rd32(m + p);
        p += 4;
        if (sp & 1) { r->pid = rd64(m + p); p += 8; }
        r->ncopy = (sp >> 1) & 15;
        r->nmove = (sp >> 5) & 15;
        for (uint32_t i = 0; i < r->ncopy; i++, p += 4) r->copy[i] = rd32(m + p);
        for (uint32_t i = 0; i < r->nmove; i++, p += 4) r->move[i] = rd32(m + p);
    }
    parse_buffers(m, &p, r->x, h.nx, &r->nx, true);
    parse_buffers(m, &p, r->a, h.na, &r->na, false);
    parse_buffers(m, &p, r->b, h.nb, &r->nb, false);
    {
        uint32_t dummy = 0;
        ipc_buffer wbuf[IPC_MAX_BUF];
        parse_buffers(m, &p, wbuf, h.nw, &dummy, false);
    }
    h.data_off = p;
    /* receive list (C buffers) after the data words */
    if (h.c_mode >= 2) {
        uint32_t cp = p + h.data_words * 4, n = h.c_mode == 2 ? 1 : h.c_mode - 2;
        for (uint32_t i = 0; i < n && cp + 8 <= sizeof m && i < IPC_MAX_BUF; i++, cp += 8) {
            r->c[r->nc].addr = rd32(m + cp);
            r->c[r->nc].size = rd32(m + cp + 4) >> 16;
            r->nc++;
        }
    }
    payload = (p + 15) & ~15u;

    if (h.type == HIPC_CLOSE) {
        free(r);
        return RC_SUCCESS;
    }
    if (h.type == HIPC_CONTROL || h.type == HIPC_CONTROL_CTX) {
        uint32_t cmd = rd32(m + payload + 8);
        if (k->trace_ipc)
            LOGI(SUB_IPC, "control %u on handle 0x%X (%s)", cmd, handle, s->obj->name);
        r->self = s->obj;
        r->cmd = cmd;
        r->in = m + payload + 16;
        r->in_size = 0x100 - payload - 16;
        rc = 0;
        switch (cmd) {
        case 0:   /* ConvertCurrentObjectToDomain */
            if (!s->domain) {
                if (!(s->domain = calloc(1, sizeof *s->domain))) { rc = RC_OUT_OF_MEMORY; break; }
                s->domain->refs = 1;
                ipc_object_ref(s->obj);
                domain_add(s, s->obj);
            }
            ipc_out_u32(r, 1);
            break;
        case 1: { /* CopyFromCurrentDomain */
            hos_object *o = domain_get(s, ipc_in_u32(r, 0));
            if (!o) { rc = 0x3D60A; break; }
            ipc_object_ref(o);
            ipc_out_copy_handle(r, ipc_new_session(k, o));
            break;
        }
        case 2: case 4:   /* CloneCurrentObject(Ex) */
            ipc_out_move_handle(r, clone_session(k, s));
            break;
        case 3:   /* QueryPointerBufferSize */
            ipc_out_u32(r, POINTER_BUFFER_SIZE);
            break;
        default:
            kernel_stop(k, KS_UNWRITTEN, "IPC control command %u isn't written yet", cmd);
            free(r);
            return RC_SUCCESS;
        }
        write_response(tls, k, s, r, rc, false);
        free(r);
        return RC_SUCCESS;
    }
    if (h.type != HIPC_REQUEST && h.type != HIPC_REQUEST_CTX) {
        kernel_stop(k, KS_UNWRITTEN, "IPC message type %u isn't written yet", h.type);
        free(r);
        return RC_SUCCESS;
    }
    target = s->obj;
    if (k->trace_ipc)
        LOGI(SUB_IPC, "request on handle 0x%X (%s%s)", handle, s->obj->name, s->domain ? ", domain" : "");
    if (s->domain) {
        uint32_t dcmd = m[payload], nin = m[payload + 1], dsize = rd16(m + payload + 2), id = rd32(m + payload + 4);
        domain = true;
        target = domain_get(s, id);
        if (dcmd == 2) {   /* CloseVirtualHandle */
            if (target) {
                ipc_object_unref(target);
                s->domain->obj[id - 1] = NULL;
            }
            r->self = s->obj;
            write_response(tls, k, s, r, 0, false);
            free(r);
            return RC_SUCCESS;
        }
        if (!target || dcmd != 1) {
            LOGE(SUB_IPC, "domain message %u to unknown object %u", dcmd, id);
            free(r);
            return RC_INVALID_HANDLE;
        }
        payload += 16;
        r->in_size = dsize >= 16 ? dsize - 16 : 0;
        for (uint32_t i = 0; i < nin && i < IPC_MAX_OBJECTS && payload + dsize + i * 4 + 4 <= sizeof m; i++)
            r->in_objects[r->nin_objects++] = domain_get(s, rd32(m + payload + dsize + i * 4));
    } else {
        uint32_t end = h.data_off + h.data_words * 4;
        r->in_size = end > payload + 16 ? end - payload - 16 : 0;
    }
    if (payload + 16 > sizeof m || rd32(m + payload) != CMIF_IN_MAGIC) {
        LOGE(SUB_IPC, "%s: not a CMIF request (type %u, payload at 0x%X): %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X",
             target->name, h.type, payload, rd32(m), rd32(m + 4), rd32(m + 8), rd32(m + 12), rd32(m + 16), rd32(m + 20),
             rd32(m + 24), rd32(m + 28), rd32(m + 32), rd32(m + 36), rd32(m + 40), rd32(m + 44));
        free(r);
        return RC_INVALID_ADDRESS;
    }
    if (payload + 16 + r->in_size > sizeof m)
        r->in_size = sizeof m - payload - 16;
    r->self = target;
    r->cmd = rd32(m + payload + 8);
    r->in = m + payload + 16;
    rc = target->handle(target, r);
    if (k->trace_ipc || r->stop)
        LOGI(SUB_IPC, "%s command %u -> 0x%X", target->name, r->cmd, rc);
    if (!r->stop)
        write_response(tls, k, s, r, rc, domain);
    free(r);
    return RC_SUCCESS;
}
