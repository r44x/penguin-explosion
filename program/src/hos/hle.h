/* Functions replaced in the game's code: each becomes a two-instruction thunk
   ("svc #0x10000+n; bx lr") that the kernel routes to a host function. Used for NVN, the
   display (nn::vi), the graphics driver set-up (nv::) and, later, the movie library. */
#ifndef PEN_HOS_HLE_H
#define PEN_HOS_HLE_H

#include "hos/kernel.h"

#define HLE_SVC_BASE 0x10000u
#define HLE_MAX 4096
#define HLE_CODE 0x0F000000u          /* thunks (RX) */
#define HLE_CODE_SIZE (HLE_MAX * 8)
#define HLE_DATA 0x0F100000u          /* guest memory for objects the host hands out (RW) */
#define HLE_DATA_SIZE 0x00F00000u

typedef struct hle_call {
    kernel *k;
    kthread *t;
    a32_cpu *c;
    void *user;
    const char *name;
    bool skip;      /* a hook's pre handler sets it to return at once (r0 as it left it), without the original */
} hle_call;

typedef void (*hle_fn)(hle_call *h);

/* Maps the thunk and data areas. */
bool hle_init(kernel *k);
/* A new thunk; returns its guest address (0 if the table is full). */
uint32_t hle_thunk(kernel *k, const char *name, hle_fn fn, void *user);
/* Replaces an exported function (by mangled name) with a thunk. false if the symbol isn't there. */
bool hle_replace(kernel *k, const char *symbol, const char *name, hle_fn fn, void *user);
/* Runs host code around an exported function, keeping the original: pre runs on entry, post
   (may be NULL) after it returns, with r0 holding its result (hle_hook_arg() gives its first
   argument). The function's first three instructions must not depend on the PC. */
bool hle_hook(kernel *k, const char *symbol, const char *name, hle_fn pre, hle_fn post, void *user);
/* In a post handler: the hooked call's first argument. */
uint32_t hle_hook_arg(const hle_call *h);

/* Called by the kernel for svc numbers from HLE_SVC_BASE. Kernel lock held. */
/* The name a replaced function was registered with (NULL past the table). */
const char *hle_entry_name(uint32_t index);
void hle_dispatch(kernel *k, kthread *t, uint32_t index);
/* Zeroed guest memory from the data area (8-aligned), 0 if exhausted. */
uint32_t hle_alloc(uint32_t size);
/* The n-th 32-bit argument (r0-r3, then the stack). */
uint32_t hle_arg(const hle_call *h, int n);
/* Stops the game: "<name> isn't written yet". */
void hle_unwritten(hle_call *h);

/* Installs the graphics-side replacements (nv::, nn::vi, nvnBootstrapLoader). */
void hle_install_graphics(kernel *k);

#endif
