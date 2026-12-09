#include "hos/hle.h"

#include "core/log.h"
#include "hos/memory.h"

#include <string.h>

typedef struct {
    const char *name;
    hle_fn fn;
    void *user;
} hle_entry;

static hle_entry table[HLE_MAX];
static uint32_t count;
static uint32_t data_next;

bool hle_init(kernel *k)
{
    (void)k;
    count = 0;
    data_next = HLE_DATA;
    /* not MS_CODE: rtld links every code region it finds */
    return mem_map(HLE_CODE, HLE_CODE_SIZE, MEM_R | MEM_X, MS_STATIC) &&
           mem_map(HLE_DATA, HLE_DATA_SIZE, MEM_R | MEM_W, MS_NORMAL);
}

static void write_thunk(uint32_t addr, uint32_t index)
{
    mem_wr32(addr, 0xEF000000u | (HLE_SVC_BASE + index));   /* svc #0x10000+index */
    mem_wr32(addr + 4, 0xE12FFF1Eu);                         /* bx lr */
}

static uint32_t new_entry(const char *name, hle_fn fn, void *user)
{
    if (count == HLE_MAX) {
        LOGE(SUB_HOS, "HLE table full");
        return HLE_MAX;
    }
    table[count] = (hle_entry){name, fn, user};
    return count++;
}

uint32_t hle_thunk(kernel *k, const char *name, hle_fn fn, void *user)
{
    uint32_t i = new_entry(name, fn, user), addr;
    (void)k;
    if (i == HLE_MAX)
        return 0;
    addr = HLE_CODE + i * 8;
    write_thunk(addr, i);
    return addr;
}

bool hle_replace(kernel *k, const char *symbol, const char *name, hle_fn fn, void *user)
{
    uint32_t addr = loader_find_symbol(&k->img, symbol), i;
    if (!addr || (addr & 3)) {
        LOGW(SUB_HOS, "can't replace %s: symbol not found", name);
        return false;
    }
    if ((i = new_entry(name, fn, user)) == HLE_MAX)
        return false;
    write_thunk(addr, i);
    LOGD(SUB_HOS, "replaced %s at 0x%08X", name, addr);
    return true;
}

/* ---- hooks: svc + jump to a trampoline that runs the moved instructions ---- */

typedef struct {
    hle_fn pre, post;
    void *user;
    uint32_t post_thunk;
} hook_info;

static hook_info hooks[64];
static int nhooks;

static void hook_post_entry(hle_call *h)
{
    hook_info *hi = h->user;
    kthread *t = h->t;
    if (t->hook_depth <= 0) {
        kernel_stop(h->k, KS_CPU_STOP, "hook return without a call (%s)", h->name);
        return;
    }
    t->hook_depth--;
    h->user = hi->user;
    if (hi->post) hi->post(h);
    h->c->r[14] = t->hook_lr[t->hook_depth];   /* the thunk's "bx lr" returns to the real caller */
}

static void hook_pre_entry(hle_call *h)
{
    hook_info *hi = h->user;
    kthread *t = h->t;
    h->user = hi->user;
    if (hi->pre) hi->pre(h);
    if (h->skip) {   /* answered by the host: back to the caller, the original never runs */
        h->c->pc = h->c->r[14] & ~3u;
        return;
    }
    if (hi->post) {
        if (t->hook_depth == 16) {
            kernel_stop(h->k, KS_CPU_STOP, "hooks nested too deeply (%s)", h->name);
            return;
        }
        t->hook_lr[t->hook_depth] = h->c->r[14];
        t->hook_arg[t->hook_depth] = h->c->r[0];
        t->hook_depth++;
        h->c->r[14] = hi->post_thunk;
    }
}

uint32_t hle_hook_arg(const hle_call *h)
{
    return h->t->hook_arg[h->t->hook_depth];   /* valid in the post handler (depth already popped) */
}

static bool pc_relative(uint32_t i)
{
    if ((i >> 28) == 0xF || ((i >> 25) & 7) == 5) return true;          /* unconditional space, branches */
    if (((i >> 12) & 15) == 15) return true;                            /* writes the PC */
    if (((i >> 16) & 15) == 15 || (i & 15) == 15) return true;          /* reads the PC */
    return false;
}

bool hle_hook(kernel *k, const char *symbol, const char *name, hle_fn pre, hle_fn post, void *user)
{
    uint32_t addr = loader_find_symbol(&k->img, symbol), i, tramp, words[3];
    hook_info *hi;
    if (!addr || (addr & 3) || nhooks == 64) {
        LOGW(SUB_HOS, "can't hook %s", name);
        return false;
    }
    for (int w = 0; w < 3; w++) {
        words[w] = mem_rd32(addr + (uint32_t)w * 4);
        if (pc_relative(words[w])) {
            LOGW(SUB_HOS, "can't hook %s: instruction %08X depends on the PC", name, words[w]);
            return false;
        }
    }
    hi = &hooks[nhooks++];
    hi->pre = pre;
    hi->post = post;
    hi->user = user;
    if (post && !(hi->post_thunk = hle_thunk(k, name, hook_post_entry, hi)))
        return false;
    /* trampoline: the three moved instructions, then back to the function */
    if ((i = new_entry(name, hook_pre_entry, hi)) == HLE_MAX || count + 3 > HLE_MAX)
        return false;
    tramp = HLE_CODE + count * 8;   /* 20 bytes: take three thunk slots */
    count += 3;
    for (int w = 0; w < 3; w++) mem_wr32(tramp + (uint32_t)w * 4, words[w]);
    mem_wr32(tramp + 12, 0xE51FF004u);           /* ldr pc, [pc, #-4] */
    mem_wr32(tramp + 16, addr + 12);
    mem_wr32(addr, 0xEF000000u | (HLE_SVC_BASE + i));
    mem_wr32(addr + 4, 0xE51FF004u);             /* ldr pc, [pc, #-4] */
    mem_wr32(addr + 8, tramp);
    LOGD(SUB_HOS, "hooked %s at 0x%08X", name, addr);
    return true;
}

const char *hle_entry_name(uint32_t index) { return index < count ? table[index].name : NULL; }

void hle_dispatch(kernel *k, kthread *t, uint32_t index)
{
    hle_call h = {k, t, &t->cpu, NULL, NULL, false};
    if (index >= count) {
        kernel_stop(k, KS_UNWRITTEN, "unknown replaced-function call %u", index);
        return;
    }
    h.user = table[index].user;
    h.name = table[index].name;
    table[index].fn(&h);
}

uint32_t hle_alloc(uint32_t size)
{
    uint32_t a = data_next;
    size = (size + 7) & ~7u;
    if (size > HLE_DATA + HLE_DATA_SIZE - data_next) {
        LOGE(SUB_HOS, "HLE data area exhausted");
        return 0;
    }
    data_next += size;
    memset(mem_ptr(a), 0, size);
    return a;
}

uint32_t hle_arg(const hle_call *h, int n)
{
    uint32_t sp;
    if (n < 4)
        return h->c->r[n];
    sp = h->c->r[13] + (uint32_t)(n - 4) * 4;
    return mem_ok(sp, 4, MEM_R) ? mem_rd32(sp) : 0;
}

void hle_unwritten(hle_call *h)
{
    char where[200];
    loader_describe(&h->k->img, h->c->r[14], where, sizeof where);
    h->k->stop_thread = h->t;
    kernel_stop(h->k, KS_UNWRITTEN, "%s isn't written yet (called from %s)", h->name, where);
}
