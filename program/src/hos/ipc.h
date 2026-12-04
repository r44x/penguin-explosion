/* IPC: the HIPC message format (in the thread's TLS), CMIF commands, sessions and domains, and
   the service objects that answer them. Services are written in C here, at the command level. */
#ifndef PEN_HOS_IPC_H
#define PEN_HOS_IPC_H

#include <stdbool.h>
#include <stdint.h>

struct kernel;
typedef struct hos_object hos_object;

typedef struct {
    uint32_t addr, size;
} ipc_buffer;

#define IPC_MAX_BUF 8
#define IPC_MAX_HANDLES 8
#define IPC_MAX_OBJECTS 8

typedef struct ipc_req {
    struct kernel *k;
    hos_object *self;
    uint32_t cmd;
    /* input */
    const uint8_t *in;          /* the command's parameters (after the CMIF header) */
    uint32_t in_size;
    uint64_t pid;
    uint32_t copy[IPC_MAX_HANDLES], ncopy;
    uint32_t move[IPC_MAX_HANDLES], nmove;
    ipc_buffer x[IPC_MAX_BUF], a[IPC_MAX_BUF], b[IPC_MAX_BUF], c[IPC_MAX_BUF];
    uint32_t nx, na, nb, nc;
    hos_object *in_objects[IPC_MAX_OBJECTS];
    uint32_t nin_objects;
    /* output */
    uint8_t out[0x100];
    uint32_t out_size;
    uint32_t out_copy[IPC_MAX_HANDLES], nout_copy;
    uint32_t out_move[IPC_MAX_HANDLES], nout_move;
    hos_object *out_objects[IPC_MAX_OBJECTS];
    uint32_t nout_objects;
    bool stop;                  /* the command isn't written: stop the run (why is in the kernel) */
} ipc_req;

struct hos_object {
    const char *name;           /* "fsp-srv", "nn::fssrv::sf::IFileSystem", ... */
    uint32_t (*handle)(hos_object *self, ipc_req *r);   /* returns the result code */
    void (*destroy)(hos_object *self);
    void *state;
    int refs;
};

/* A new object with one reference. */
hos_object *ipc_object_new(const char *name, uint32_t (*handle)(hos_object *, ipc_req *), void *state);
void ipc_object_ref(hos_object *o);
void ipc_object_unref(hos_object *o);

/* Output helpers for command handlers. */
void ipc_out_u32(ipc_req *r, uint32_t v);
void ipc_out_u64(ipc_req *r, uint64_t v);
void ipc_out_bytes(ipc_req *r, const void *p, uint32_t n);
void ipc_out_object(ipc_req *r, hos_object *o);   /* takes the reference */
void ipc_out_copy_handle(ipc_req *r, uint32_t h);
void ipc_out_move_handle(ipc_req *r, uint32_t h);
uint32_t ipc_in_u32(const ipc_req *r, uint32_t off);
uint64_t ipc_in_u64(const ipc_req *r, uint32_t off);
/* Stops the run with "<object> command <n> isn't written yet". */
uint32_t ipc_unwritten(ipc_req *r);

/* Kernel side. */
uint32_t ipc_connect_named_port(struct kernel *k, const char *name, uint32_t *handle);
/* For reports: the service or interface behind a session handle (NULL if it isn't one). */
const char *ipc_session_name(struct kernel *k, uint32_t handle);
uint32_t ipc_send_sync_request(struct kernel *k, uint32_t handle, uint32_t tls);
uint32_t ipc_new_session(struct kernel *k, hos_object *o);   /* a client session handle; takes the reference */
void ipc_session_close(void *session);                       /* from kernel_handle_close */

/* Services: name -> object. NULL if the service isn't written. */
hos_object *services_open(struct kernel *k, const char *name);

#endif
