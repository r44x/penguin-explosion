#include "hos/kernel.h"

#include "core/log.h"
#include "hos/hle.h"
#include "hos/ipc.h"
#include "hos/memory.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TLS_SLOT 0x200u
#define MUTEX_HAS_WAITERS 0x40000000u
#define SLICE 0x100000u          /* instructions between checks of the step limit */
#define DET_SLICE 200000         /* deterministic mode: instructions before the token moves on (0.2 ms) */
static int det_slice = DET_SLICE; /* PEN_DET_SLICE=<n> for development: shorter turns, to find where two runs part */
#define DET_POLL_NS 10000u       /* deterministic mode: what a poll that finds nothing, or a yield, costs */

static kernel *g_kernel;          /* one game per process */

/* frame stepping: the clock stands still from clock_frozen_at, and loses clock_paused afterwards */
static volatile uint64_t clock_frozen_at, clock_paused;

void kernel_clock_freeze(bool frozen)
{
    uint64_t now = pen_now_ns();
    if (frozen && !clock_frozen_at) clock_frozen_at = now;
    else if (!frozen && clock_frozen_at) {
        clock_paused += now - clock_frozen_at;
        clock_frozen_at = 0;
    }
}

static uint64_t det_now(const kernel *k)
{
    /* the token holder's instructions since its slice started count before they're added */
    const kthread *tok = k->token;
    return k->vtime + (tok ? tok->cpu.steps - k->slice_base : 0);
}

uint64_t kernel_now_ns(void)
{
    kernel *k = g_kernel;
    uint64_t frozen;
    if (k && k->det)
        return det_now(k);
    frozen = clock_frozen_at;
    return (frozen ? frozen : pen_now_ns()) - clock_paused;
}

bool kernel_is_deterministic(void) { return g_kernel && g_kernel->det; }
pen_mutex *kernel_host_wait_lock(void) { return g_kernel && !g_kernel->det ? &g_kernel->lock : NULL; }

static FILE *det_trace_file(void)
{
    static FILE *f;
    static bool tried;
    if (!tried) {
        const char *path = getenv("PEN_DET_TRACE");
        tried = true;
        f = path ? fopen(path, "w") : NULL;
    }
    return f;
}

void kernel_det_trace(unsigned frame)
{
    FILE *f = det_trace_file();
    kernel *k = g_kernel;
    if (!f || !k) return;
    fprintf(f, "%u %llu", frame, (unsigned long long)kernel_now_ns());
    for (int i = 0; i < k->nthreads; i++) fprintf(f, " %llu", (unsigned long long)k->threads[i]->cpu.steps);
    fputc('\n', f);
    fflush(f);
}

static uint64_t host_ticks(void)
{
    /* the Switch's system counter runs at 19.2 MHz */
    uint64_t ns = kernel_now_ns();
    return ns / 1000000000u * 19200000u + ns % 1000000000u * 192u / 10000u;
}

/* ---- deterministic mode: one thread at a time, in thread order, on the virtual clock ----
   Every guest thread keeps its host thread (recompiled code nests guest calls on the host stack, so
   a guest thread can't be moved between host threads), but only the one holding the token runs.
   The token moves on when its holder has run DET_SLICE instructions, waits or ends; it goes to the
   next runnable thread after it in creation order. The clock is 1 ns per instruction run; when no
   thread can run it jumps to the earliest deadline or timer. All of it happens at points that
   depend only on the game's own instructions, so a run repeats exactly. */

static void det_account(kernel *k, kthread *t)
{
    uint64_t n = t->cpu.steps - k->slice_base;
    k->vtime += n;
    k->slice_base = t->cpu.steps;
    t->det_left -= (int64_t)n;
}

/* Timers due and sleeps whose deadline passed, at the current virtual time. */
static void det_tick(kernel *k)
{
    for (;;) {
        int best = -1;
        for (int i = 0; i < KERNEL_MAX_TIMERS; i++)
            if (k->timers[i].on && k->timers[i].next <= k->vtime && (best < 0 || k->timers[i].next < k->timers[best].next))
                best = i;
        if (best < 0)
            break;
        k->timers[best].next += k->timers[best].period;
        k->timers[best].fn(k->timers[best].arg);
    }
    for (int i = 0; i < k->nthreads; i++) {
        kthread *c = k->threads[i];
        if (c->started && !c->exited && !c->det_ready && c->det_deadline && c->det_deadline <= k->vtime) {
            c->det_ready = c->det_timedout = true;
            c->det_deadline = 0;
        }
    }
}

/* The earliest timer or sleep deadline, 0 if none. */
static uint64_t det_next_event(const kernel *k)
{
    uint64_t next = 0;
    for (int i = 0; i < KERNEL_MAX_TIMERS; i++)
        if (k->timers[i].on && (!next || k->timers[i].next < next))
            next = k->timers[i].next;
    for (int i = 0; i < k->nthreads; i++) {
        const kthread *c = k->threads[i];
        if (c->started && !c->exited && !c->det_ready && c->det_deadline && (!next || c->det_deadline < next))
            next = c->det_deadline;
    }
    return next;
}

static bool det_runnable(const kthread *t) { return t->started && !t->exited && t->det_ready; }

/* Gives the token to the next runnable thread after `after` (NULL: from the first), advancing the
   clock while none is. Kernel lock held. */
static void det_pick(kernel *k, kthread *after)
{
    int start = after ? after->index + 1 : 0;
    k->token = NULL;
    while (k->state == KS_RUNNING) {
        uint64_t next;
        for (int i = 0; i < k->nthreads; i++) {
            kthread *c = k->threads[(start + i) % k->nthreads];
            if (det_runnable(c)) {
                FILE *f = det_trace_file();
                if (f && after)   /* development: each handover, with where the last holder stopped */
                    fprintf(f, "  %d %llu %08X -> %d at %llu\n", after->index, (unsigned long long)after->cpu.steps, after->cpu.pc,
                            c->index, (unsigned long long)k->vtime);
                k->token = c;
                k->slice_base = c->cpu.steps;
                pen_cond_signal(&c->cv);
                return;
            }
        }
        if (!(next = det_next_event(k)))
            return;   /* every thread waits on something only the host can give: the next wake picks */
        if (next > k->vtime)
            k->vtime = next;
        det_tick(k);
    }
}

/* A poll that found nothing or a yield: the token moves on and the clock moves 10 us, so a thread
   polling in a loop (Prinny's main thread polls one handle about 3,200 times a frame) lets the others
   run and time pass, as on the console, instead of spinning through its whole turn. */
static void det_wait_token(kernel *k, kthread *t);

static void det_yield(kernel *k, kthread *t)
{
    bool alone = true;
    det_account(k, t);
    for (int i = 0; i < k->nthreads; i++)
        if (k->threads[i] != t && det_runnable(k->threads[i]))
            alone = false;
    k->vtime += DET_POLL_NS;
    if (alone) {   /* nothing else can run: what it polls for comes at the next deadline at the earliest */
        uint64_t next = det_next_event(k);
        if (next > k->vtime)
            k->vtime = next;
    }
    det_tick(k);
    det_pick(k, t);
    det_wait_token(k, t);
}

/* Waits (kernel lock held) until t holds the token or the process stops. */
static void det_wait_token(kernel *k, kthread *t)
{
    while (k->state == KS_RUNNING && k->token != t)
        pen_cond_wait(&t->cv, &k->lock);
}

/* A thread that waits becomes runnable again (it rechecks what it waits for when it next runs). */
static void kwake(kernel *k, kthread *t)
{
    if (!k->det) {
        pen_cond_signal(&t->cv);
        return;
    }
    if (!t->det_ready) {
        t->det_ready = true;
        t->det_timedout = false;
        t->det_deadline = 0;
    }
    if (!k->token)
        det_pick(k, NULL);
}

int kernel_timer_start(kernel *k, uint64_t period_ns, ktimer_fn fn, void *arg)
{
    for (int i = 0; i < KERNEL_MAX_TIMERS; i++) {
        if (!k->timers[i].on) {
            k->timers[i].on = true;
            k->timers[i].period = period_ns ? period_ns : 1;
            k->timers[i].next = det_now(k) + k->timers[i].period;
            k->timers[i].fn = fn;
            k->timers[i].arg = arg;
            return i;
        }
    }
    LOGE(SUB_HOS, "no free virtual timer");
    return -1;
}

void kernel_timer_stop(kernel *k, int timer)
{
    if (timer >= 0 && timer < KERNEL_MAX_TIMERS)
        k->timers[timer].on = false;
}

/* ---- handles and objects ---- */

uint32_t kernel_handle_new(kernel *k, int type, void *ptr)
{
    for (uint32_t i = 1; i < KERNEL_MAX_HANDLES; i++) {
        if (k->handles[i].type == KO_FREE) {
            k->handles[i].type = (uint8_t)type;
            k->handles[i].ptr = ptr;
            return KERNEL_HANDLE_BASE + i;
        }
    }
    LOGE(SUB_HOS, "the handle table is full");
    return 0;
}

void *kernel_handle_get(kernel *k, uint32_t h, int type)
{
    uint32_t i = h - KERNEL_HANDLE_BASE;
    if (i == 0 || i >= KERNEL_MAX_HANDLES || k->handles[i].type != type)
        return NULL;
    return k->handles[i].ptr;
}

static kthread *get_thread(kernel *k, kthread *cur, uint32_t h)
{
    return h == HANDLE_CURRENT_THREAD ? cur : kernel_handle_get(k, h, KO_THREAD);
}

bool kernel_handle_close(kernel *k, uint32_t h)
{
    uint32_t i = h - KERNEL_HANDLE_BASE;
    if (i == 0 || i >= KERNEL_MAX_HANDLES || k->handles[i].type == KO_FREE)
        return false;
    if (k->handles[i].type == KO_SESSION)
        ipc_session_close(k->handles[i].ptr);
    else if (k->handles[i].type == KO_EVENT)
        kevent_unref(k->handles[i].ptr);
    else if (k->handles[i].type == KO_SHMEM)
        kshmem_unref(k->handles[i].ptr);
    /* threads stay allocated until the kernel shuts down */
    k->handles[i].type = KO_FREE;
    k->handles[i].ptr = NULL;
    return true;
}

/* Threads blocked in WaitSynchronization re-check their handles. */
static void wake_sync_waiters(kernel *k)
{
    for (int i = 0; i < k->nthreads; i++)
        if (k->threads[i]->wait == WAIT_SYNC)
            kwake(k, k->threads[i]);
}

kevent *kevent_new(const char *name)
{
    kevent *e = calloc(1, sizeof *e);
    if (e) {
        e->name = name;
        e->refs = 1;
    }
    return e;
}

void kevent_signal(kevent *e)
{
    e->signaled = true;
    if (g_kernel)
        wake_sync_waiters(g_kernel);
}

void kevent_unref(kevent *e)
{
    if (e && --e->refs == 0)
        free(e);
}

uint32_t kernel_event_handle(kernel *k, kevent *e)
{
    e->refs++;
    return kernel_handle_new(k, KO_EVENT, e);
}

kshmem *kshmem_new(const char *name, uint32_t size)
{
    kshmem *m = calloc(1, sizeof *m);
    if (!m || !(m->own = calloc(1, size))) {
        free(m);
        return NULL;
    }
    m->name = name;
    m->size = size;
    m->data = m->own;
    m->refs = 1;
    return m;
}

void kshmem_unref(kshmem *m)
{
    if (m && --m->refs == 0) {
        free(m->own);
        free(m);
    }
}

uint32_t kernel_shmem_handle(kernel *k, kshmem *m)
{
    m->refs++;
    return kernel_handle_new(k, KO_SHMEM, m);
}

void kernel_stop(kernel *k, kernel_state why, const char *fmt, ...)
{
    va_list ap;
    if (k->state != KS_RUNNING)
        return;   /* the first reason wins */
    va_start(ap, fmt);
    vsnprintf(k->why, sizeof k->why, fmt, ap);
    va_end(ap);
    k->state = why;
    for (int i = 0; i < k->nthreads; i++) {
        k->threads[i]->cpu.halt = true;
        pen_cond_broadcast(&k->threads[i]->cv);
    }
    pen_cond_broadcast(&k->stopped);
}

/* ---- threads ---- */

static uint32_t alloc_tls(kernel *k)
{
    uint32_t t;
    if (!k->tls_page || k->tls_next >= k->tls_page + MEM_PAGE) {
        uint32_t page = mem_find_free(HOS_STACK_REGION, HOS_STACK_REGION + HOS_STACK_REGION_SIZE, MEM_PAGE);
        if (!page || !mem_map(page, MEM_PAGE, MEM_R | MEM_W, MS_THREAD_LOCAL))
            return 0;
        k->tls_page = page;
        k->tls_next = page;
    }
    t = k->tls_next;
    k->tls_next += TLS_SLOT;
    return t;
}

static kthread *thread_new(kernel *k, uint32_t entry, uint32_t arg, uint32_t stack_top, int32_t prio, int32_t core)
{
    kthread *t;
    uint32_t tls;
    if (k->nthreads == KERNEL_MAX_THREADS || !(tls = alloc_tls(k)) || !(t = calloc(1, sizeof *t)))
        return NULL;
    t->k = k;
    t->index = k->nthreads;
    t->id = 0x50 + (uint64_t)k->nthreads;
    t->prio = prio;
    t->core = core;
    t->tls = tls;
    pen_cond_init(&t->cv);
    a32_reset(&t->cpu);
    t->cpu.ticks = host_ticks;
    t->cpu.hist = t->hist;
    t->cpu.pc = entry & ~1u;
    t->cpu.thumb = entry & 1;
    t->cpu.r[0] = arg;
    t->cpu.r[13] = stack_top;
    t->cpu.tpidruro = tls;
    if (!(t->handle = kernel_handle_new(k, KO_THREAD, t))) {
        free(t);
        return NULL;
    }
    k->threads[k->nthreads++] = t;
    return t;
}

static void thread_main(void *p);
static bool profile_svc;

static bool thread_start(kernel *k, kthread *t)
{
    if (t->started)
        return false;
    t->started = true;
    t->det_ready = true;
    t->det_left = det_slice;
    if (!pen_thread_start(&t->host, thread_main, t, "guest")) {
        t->started = false;
        LOGE(SUB_HOS, "can't start a host thread");
        return false;
    }
    (void)k;
    return true;
}

/* Waits on the thread's condition variable until woken, the deadline passes (deadline 0 = none)
   or the process stops. Returns false on timeout. Kernel lock held. */
static bool thread_sleep(kernel *k, kthread *t, uint64_t deadline)
{
    if (k->state != KS_RUNNING)
        return true;
    if (k->det) {   /* deadlines are on the virtual clock; the token goes to the next thread */
        det_account(k, t);
        if (deadline && deadline <= k->vtime)
            return false;
        t->det_ready = false;
        t->det_timedout = false;
        t->det_deadline = deadline;
        det_pick(k, t);
        det_wait_token(k, t);
        return !t->det_timedout;
    }
    if (!deadline) {
        pen_cond_wait(&t->cv, &k->lock);
        return true;
    }
    {
        uint64_t now = pen_now_ns();
        if (now >= deadline)
            return false;
        return pen_cond_wait_ns(&t->cv, &k->lock, deadline - now) || pen_now_ns() < deadline;
    }
}

static uint64_t deadline_for(int64_t timeout_ns)
{
    if (timeout_ns < 0)
        return 0;
    return (g_kernel && g_kernel->det ? det_now(g_kernel) : pen_now_ns()) + (uint64_t)timeout_ns + 1;
}

/* ---- boot and shutdown ---- */

bool kernel_boot(kernel *k, storage *exefs, const kernel_config *cfg, char *msg, size_t cap)
{
    uint32_t stack_size, stack;
    kthread *t;
    memset(k, 0, sizeof *k);
    k->cfg = *cfg;
    k->det = cfg->deterministic;
    a32_exact_slices = k->det;   /* slices end where recompiled code checks, whatever is recompiled */
    pen_mutex_init(&k->lock);
    pen_cond_init(&k->stopped);
    g_kernel = k;
    if (!mem_init()) {
        snprintf(msg, cap, "can't reserve the game's address space");
        return false;
    }
    if (!loader_load(&k->img, exefs, HOS_CODE_BASE, msg, cap))
        return false;
    if (!hle_init(k)) {
        snprintf(msg, cap, "can't map the replaced-function area");
        return false;
    }
    hle_install_graphics(k);
    stack_size = (k->img.main_stack ? k->img.main_stack : 0x100000) + MEM_PAGE - 1;
    stack_size &= ~(MEM_PAGE - 1);
    stack = mem_find_free(HOS_STACK_REGION, HOS_STACK_REGION + HOS_STACK_REGION_SIZE, stack_size);
    if (!stack || !mem_map(stack, stack_size, MEM_R | MEM_W, MS_STACK)) {
        snprintf(msg, cap, "can't map the main thread's stack");
        return false;
    }
    t = thread_new(k, k->img.entry, 0, stack + stack_size, k->img.main_prio, k->img.main_core);
    if (!t) {
        snprintf(msg, cap, "can't create the main thread");
        return false;
    }
    /* the loader starts the first module with r0 = 0 and r1 = the main thread's handle */
    t->cpu.r[1] = t->handle;
    k->state = KS_RUNNING;
    LOGI(SUB_HOS, "main thread: entry 0x%08X, stack 0x%08X-0x%08X, TLS 0x%08X, priority %u, core %u", k->img.entry, stack,
         stack + stack_size, t->tls, k->img.main_prio, k->img.main_core);
    return true;
}

void kernel_shutdown(kernel *k)
{
    pen_mutex_lock(&k->lock);   /* objects are destroyed under the lock, like during the run */
    for (uint32_t i = 1; i < KERNEL_MAX_HANDLES; i++)
        kernel_handle_close(k, KERNEL_HANDLE_BASE + i);
    pen_mutex_unlock(&k->lock);
    for (int i = 0; i < k->nthreads; i++)
        free(k->threads[i]);
    k->nthreads = 0;
    loader_free(&k->img);
    mem_shutdown();
    g_kernel = NULL;
}

/* ---- supervisor calls ---- */

static void set64(a32_cpu *c, int lo, uint64_t v)
{
    c->r[lo] = (uint32_t)v;
    c->r[lo + 1] = (uint32_t)(v >> 32);
}

static bool guest_string(uint32_t addr, uint32_t len, char *out, size_t cap)
{
    if (len >= cap) len = (uint32_t)cap - 1;
    if (len && !mem_ok(addr, len, MEM_R))
        return false;
    memcpy(out, mem_ptr(addr), len);
    out[len] = 0;
    return true;
}

static uint32_t svc_query_memory(a32_cpu *c)
{
    uint32_t info = c->r[0], addr = c->r[2];
    mem_region r;
    uint8_t out[0x28];
    if (!mem_ok(info, sizeof out, MEM_W))
        return RC_INVALID_ADDRESS;
    mem_query(addr, &r);
    memset(out, 0, sizeof out);
    memcpy(out, &(uint64_t){r.base}, 8);
    memcpy(out + 8, &(uint64_t){r.size ? r.size : 0x100000000ull}, 8);
    memcpy(out + 0x10, &r.state, 4);
    memcpy(out + 0x18, &r.perm, 4);
    memcpy(mem_ptr(info), out, sizeof out);
    c->r[1] = 0;   /* page info */
    return RC_SUCCESS;
}

static uint32_t svc_set_heap_size(kernel *k, a32_cpu *c)
{
    uint32_t size = c->r[1];
    if (size & 0x1FFFFF)
        return RC_INVALID_SIZE;   /* multiples of 2 MiB */
    if (size > HOS_HEAP_REGION_SIZE)
        return RC_OUT_OF_MEMORY;
    if (size > k->heap_size) {
        if (!mem_map(HOS_HEAP_REGION + k->heap_size, size - k->heap_size, MEM_R | MEM_W, MS_NORMAL))
            return RC_OUT_OF_MEMORY;
    } else if (size < k->heap_size) {
        mem_unmap(HOS_HEAP_REGION + size, k->heap_size - size);
    }
    k->heap_size = size;
    c->r[1] = HOS_HEAP_REGION;
    return RC_SUCCESS;
}

/* MapMemory / UnmapMemory (r0 dst, r1 src, r2 size): the SDK maps thread stacks from the heap
   into the stack region. The source becomes inaccessible while mapped; the pages are copied
   (each side has its own host pages) and copied back on unmap. */
static uint32_t svc_map_memory(a32_cpu *c, bool map)
{
    uint32_t dst = c->r[0], src = c->r[1], size = c->r[2];
    mem_region r;
    if ((dst | src | size) & (MEM_PAGE - 1) || !size)
        return RC_INVALID_SIZE;
    if (map) {
        if (!mem_ok(src, size, MEM_R | MEM_W))
            return RC_INVALID_ADDRESS;
        mem_query(dst, &r);
        if (r.state != MS_FREE || dst - r.base + (uint64_t)size > (r.size ? r.size : 0x100000000ull))
            return RC_INVALID_ADDRESS;
        if (!mem_map(dst, size, MEM_R | MEM_W, dst >= HOS_STACK_REGION && dst < HOS_STACK_REGION + HOS_STACK_REGION_SIZE ? MS_STACK : MS_ALIAS))
            return RC_OUT_OF_MEMORY;
        memcpy(mem_ptr(dst), mem_ptr(src), size);
        mem_protect(src, size, 0);
    } else {
        if (!mem_ok(dst, size, MEM_R | MEM_W))
            return RC_INVALID_ADDRESS;
        mem_protect(src, size, MEM_R | MEM_W);
        memcpy(mem_ptr(src), mem_ptr(dst), size);
        mem_unmap(dst, size);
    }
    return RC_SUCCESS;
}

static uint32_t svc_get_info(kernel *k, a32_cpu *c)
{
    uint32_t type = c->r[1];
    uint64_t sub = (uint64_t)c->r[3] << 32 | c->r[0], v;
    const loaded_module *last = &k->img.mods[k->img.count - 1];
    switch (type) {
    case 0: v = 0xF; break;                                  /* allowed cores */
    case 1: v = 0xFFFFFFFFFFFFFFFFull; break;                /* allowed priorities */
    case 2: v = HOS_ALIAS_REGION; break;
    case 3: v = HOS_ALIAS_REGION_SIZE; break;
    case 4: v = HOS_HEAP_REGION; break;
    case 5: v = HOS_HEAP_REGION_SIZE; break;
    case 6: case 21: v = 0xCD500000ull; break;               /* an application's memory pool (3285 MB) */
    case 7: case 22: v = k->heap_size + (last->base + last->size - HOS_CODE_BASE); break;
    case 8: v = 0; break;                                    /* no debugger */
    case 11: v = 0x0123456789ABCDEFull ^ (sub * 0x9E3779B97F4A7C15ull); break;   /* random entropy */
    case 12: v = HOS_CODE_BASE; break;                       /* ASLR region */
    case 13: v = 0xFFE00000u - HOS_CODE_BASE; break;
    case 14: v = HOS_STACK_REGION; break;
    case 15: v = HOS_STACK_REGION_SIZE; break;
    case 16: case 17: v = 0; break;
    case 18: v = 0; break;                                   /* program ID: filled by the caller's title later */
    case 20: v = 0; break;
    case 23: v = 1; break;                                   /* is an application */
    default:
        LOGW(SUB_HOS, "svcGetInfo: unknown type %u (sub 0x%llX)", type, (unsigned long long)sub);
        return RC_INVALID_ENUM;
    }
    set64(c, 1, v);
    return RC_SUCCESS;
}

static uint32_t svc_map_shared_memory(kernel *k, a32_cpu *c)
{
    kshmem *m = kernel_handle_get(k, c->r[0], KO_SHMEM);
    uint32_t addr = c->r[1], size = c->r[2];
    if (!m)
        return RC_INVALID_HANDLE;
    if (m->addr || size != ((m->size + MEM_PAGE - 1) & ~(MEM_PAGE - 1)))
        return RC_INVALID_SIZE;
    if (!mem_map(addr, size, c->r[3] & (MEM_R | MEM_W), MS_SHARED))
        return RC_INVALID_ADDRESS;
    memcpy(mem_ptr(addr), m->own, m->size);
    m->data = mem_ptr(addr);
    m->addr = addr;
    return RC_SUCCESS;
}


/* WaitSynchronization: r1 = handles, r2 = count, timeout r0 (low) r3 (high, signed ns). */
/* A game's main loop can poll one event many thousand times a second (Prinny 1 and 2's main thread
   spins on nn::oe::TryPopNotificationMessage, the applet message event, about 15,000 times a second
   between frames, 2026-12-09). Each poll took the kernel lock: a host core kept busy and a lock the
   render and sound threads wait for. So a failed zero-timeout poll of one event is remembered,
   with a reference so the event can't be freed, and the same poll again is answered without the
   lock while the event isn't signaled (poll_fast). Not in deterministic mode. Kernel lock held. */
static void poll_remember(kernel *k, kthread *t, uint32_t h)
{
    kevent *e = kernel_handle_get(k, h, KO_EVENT);
    if (!e || e == t->poll_event) return;
    kevent_unref(t->poll_event);
    e->refs++;
    t->poll_event = e;
    t->poll_handle = h;
}

/* Without the kernel lock: true if this supervisor call is the remembered poll and the event still
   isn't signaled (the answer, a timeout, is set). Anything else takes the normal path. A signal
   racing with this read is a poll that came a moment earlier, which the game can't tell apart. */
static bool poll_fast(kernel *k, kthread *t)
{
    a32_cpu *c = &t->cpu;
    uint32_t h, i;
    kevent *e = t->poll_event;
    if (!e || c->svc_imm != 0x18 || c->r[0] || c->r[3] || c->r[2] != 1 || t->cancelled || !mem_ok(c->r[1], 4, MEM_R))
        return false;
    h = mem_rd32(c->r[1]);
    i = h - KERNEL_HANDLE_BASE;
    if (h != t->poll_handle || i == 0 || i >= KERNEL_MAX_HANDLES)
        return false;
    if (*(volatile uint8_t *)&k->handles[i].type != KO_EVENT || *(void *volatile *)&k->handles[i].ptr != e ||
        *(volatile bool *)&e->signaled)
        return false;
    c->r[0] = RC_TIMEOUT;
    return true;
}

/* Without the kernel lock: SignalProcessWideKey on a key no thread waits on (the key word is 0:
   svc_wait_key sets it before it lets the mutex go, and it is cleared under the lock when the last
   waiter leaves) does nothing, so it needs no lock. Prinny 2 signals about 6,000 times a second,
   mostly with nobody waiting, and waited for the lock about 9% of the time doing so (2026-12-09). */
static bool signal_fast(kthread *t)
{
    a32_cpu *c = &t->cpu;
    if (c->svc_imm != 0x1D || (c->r[0] & 3) || !mem_ok(c->r[0], 4, MEM_R))
        return false;
    a32_fence();
    return mem_rd32(c->r[0]) == 0;
}

static uint32_t svc_wait_synchronization(kernel *k, kthread *t)
{
    a32_cpu *c = &t->cpu;
    uint32_t addr = c->r[1], count = c->r[2];
    int64_t timeout = (int64_t)((uint64_t)c->r[3] << 32 | c->r[0]);
    uint64_t deadline = deadline_for(timeout);
    if (count > 0x40 || (count && !mem_ok(addr, count * 4, MEM_R)))
        return RC_INVALID_ADDRESS;
    for (;;) {
        if (t->cancelled) {
            t->cancelled = false;
            return RC_CANCELLED;
        }
        for (uint32_t i = 0; i < count; i++) {
            uint32_t h = mem_rd32(addr + i * 4);
            kevent *e = kernel_handle_get(k, h, KO_EVENT);
            kthread *th = e ? NULL : get_thread(k, t, h);
            if (!e && !th)
                return RC_INVALID_HANDLE;
            if ((e && e->signaled) || (th && th->exited)) {
                c->r[1] = i;
                return RC_SUCCESS;
            }
        }
        if (timeout == 0 && k->det && k->state == KS_RUNNING)
            det_yield(k, t);
        if (timeout == 0 && count == 1 && !k->det)
            poll_remember(k, t, mem_rd32(addr));
        if (timeout == 0 || k->state != KS_RUNNING)
            return RC_TIMEOUT;
        t->wait = WAIT_SYNC;
        if (!thread_sleep(k, t, deadline)) {
            t->wait = WAIT_NONE;
            return RC_TIMEOUT;
        }
        t->wait = WAIT_NONE;
    }
}

/* The highest-priority thread waiting in `kind` on addr (lower number = higher priority). */
static kthread *pick_waiter(kernel *k, int kind, uint32_t addr, int *count)
{
    kthread *best = NULL;
    int n = 0;
    for (int i = 0; i < k->nthreads; i++) {
        kthread *w = k->threads[i];
        if (w->wait == kind && w->wait_addr == addr && !w->woken) {
            n++;
            if (!best || w->prio < best->prio)
                best = w;
        }
    }
    if (count)
        *count = n;
    return best;
}

/* Releases a mutex word: hands it to the highest-priority waiter, or clears it. */
static void mutex_release(kernel *k, uint32_t addr)
{
    int n;
    kthread *next = pick_waiter(k, WAIT_LOCK, addr, &n);
    if (!next) {
        mem_wr32(addr, 0);
        return;
    }
    mem_wr32(addr, next->wait_tag | (n > 1 ? MUTEX_HAS_WAITERS : 0));
    next->woken = true;
    kwake(k, next);
}

/* Takes a mutex word for thread w (woken from a condition variable): directly if it is free,
   otherwise w joins the mutex's waiters. */
static void mutex_acquire_for(kernel *k, kthread *w)
{
    uint32_t m = w->wait_mutex;
    for (;;) {
        uint32_t v = mem_rd32(m);
        if (v == 0) {
            if (mem_cas32(m, 0, w->wait_tag)) {
                w->woken = true;
                kwake(k, w);
                return;
            }
            continue;
        }
        if ((v & MUTEX_HAS_WAITERS) || mem_cas32(m, v, v | MUTEX_HAS_WAITERS)) {
            w->wait = WAIT_LOCK;
            w->wait_addr = m;
            return;
        }
    }
}

/* ArbitrateLock: r0 owner handle, r1 mutex address, r2 the caller's handle. */
static uint32_t svc_arbitrate_lock(kernel *k, kthread *t)
{
    a32_cpu *c = &t->cpu;
    uint32_t owner = c->r[0], addr = c->r[1];
    if (addr & 3 || !mem_ok(addr, 4, MEM_R | MEM_W))
        return RC_INVALID_ADDRESS;
    if (mem_rd32(addr) != (owner | MUTEX_HAS_WAITERS))
        return RC_SUCCESS;   /* released meanwhile: the caller retries in user space */
    t->wait = WAIT_LOCK;
    t->wait_addr = addr;
    t->wait_tag = c->r[2];
    t->woken = false;
    while (!t->woken && k->state == KS_RUNNING)
        thread_sleep(k, t, 0);
    t->wait = WAIT_NONE;
    return RC_SUCCESS;
}

/* WaitProcessWideKeyAtomic: r0 mutex, r1 key, r2 the caller's handle, timeout r3 (low) r4 (high). */
static uint32_t svc_wait_key(kernel *k, kthread *t)
{
    a32_cpu *c = &t->cpu;
    uint32_t mutex = c->r[0], key = c->r[1];
    int64_t timeout = (int64_t)((uint64_t)c->r[4] << 32 | c->r[3]);
    uint64_t deadline = deadline_for(timeout);
    if ((mutex | key) & 3 || !mem_ok(mutex, 4, MEM_R | MEM_W) || !mem_ok(key, 4, MEM_R | MEM_W))
        return RC_INVALID_ADDRESS;
    /* the key says "waiters" before the mutex is let go: a signal sent once the game has the mutex
       sees it (signal_fast reads it without the kernel lock) */
    mem_wr32(key, 1);
    a32_fence();
    mutex_release(k, mutex);
    t->wait = WAIT_CONDVAR;
    t->wait_addr = key;
    t->wait_mutex = mutex;
    t->wait_tag = c->r[2];
    t->woken = false;
    while (!t->woken && k->state == KS_RUNNING) {
        /* once signalled and queued on the mutex, the timeout no longer applies */
        if (!thread_sleep(k, t, t->wait == WAIT_CONDVAR ? deadline : 0) && t->wait == WAIT_CONDVAR) {
            int left;
            t->wait = WAIT_NONE;
            pick_waiter(k, WAIT_CONDVAR, key, &left);
            if (!left)
                mem_wr32(key, 0);
            return RC_TIMEOUT;
        }
    }
    t->wait = WAIT_NONE;
    return RC_SUCCESS;
}

/* SignalProcessWideKey: r0 key, r1 count (-1 = all). */
static void svc_signal_key(kernel *k, kthread *t)
{
    a32_cpu *c = &t->cpu;
    uint32_t key = c->r[0];
    int32_t count = (int32_t)c->r[1];
    int woken = 0, left = 0;
    kthread *w;
    while ((count <= 0 || woken < count) && (w = pick_waiter(k, WAIT_CONDVAR, key, NULL)) != NULL) {
        mutex_acquire_for(k, w);
        woken++;
    }
    pick_waiter(k, WAIT_CONDVAR, key, &left);
    if (!left && mem_ok(key, 4, MEM_W))
        mem_wr32(key, 0);
}

/* Returns false when the thread must stop running (exit or process stop). */
static bool dispatch_svc(kernel *k, kthread *t)
{
    a32_cpu *c = &t->cpu;
    uint32_t n = c->svc_imm, rc = RC_SUCCESS;
    char where[200];
    k->svc_count++;
    if (k->trace_svc) {
        loader_describe(&k->img, c->pc - 4, where, sizeof where);
        LOGI(SUB_HOS, "[%llx] svc 0x%02X  r0=%08X r1=%08X r2=%08X r3=%08X  from %s", (unsigned long long)t->id, n, c->r[0],
             c->r[1], c->r[2], c->r[3], where);
    }
    if (n >= HLE_SVC_BASE) {   /* a replaced function: the handler sets the return registers */
        hle_dispatch(k, t, n - HLE_SVC_BASE);
        return k->state == KS_RUNNING;
    }
    switch (n) {
    case 0x01: rc = svc_set_heap_size(k, c); break;
    case 0x04: rc = svc_map_memory(c, true); break;
    case 0x05: rc = svc_map_memory(c, false); break;
    case 0x06: rc = svc_query_memory(c); break;
    case 0x07:
        kernel_stop(k, KS_EXITED, "the game exited (svcExitProcess)");
        return false;
    case 0x08: {   /* CreateThread: r0 priority, r1 entry, r2 argument, r3 stack top, r4 core */
        kthread *nt = thread_new(k, c->r[1], c->r[2], c->r[3], (int32_t)c->r[0], (int32_t)c->r[4]);
        if (!nt) { rc = RC_OUT_OF_RESOURCE; break; }
        loader_describe(&k->img, c->r[1], where, sizeof where);
        LOGI(SUB_HOS, "thread %llx created: entry %s, priority %d, core %d", (unsigned long long)nt->id, where,
             (int)c->r[0], (int)c->r[4]);
        c->r[1] = nt->handle;
        break;
    }
    case 0x09: {   /* StartThread */
        kthread *nt = get_thread(k, t, c->r[0]);
        if (!nt) { rc = RC_INVALID_HANDLE; break; }
        if (!thread_start(k, nt)) rc = RC_OUT_OF_RESOURCE;
        break;
    }
    case 0x0A:   /* ExitThread (thread_main hands the token on) */
        t->exited = true;
        wake_sync_waiters(k);
        return false;
    case 0x0B: {   /* SleepThread: 0, -1, -2 are yields */
        int64_t ns = (int64_t)((uint64_t)c->r[1] << 32 | c->r[0]);
        if (ns <= 0 && k->det) {   /* a yield: the next runnable thread gets its turn */
            det_yield(k, t);
        } else if (ns <= 0) {
            pen_mutex_unlock(&k->lock);
            pen_yield();
            pen_mutex_lock(&k->lock);
        } else {
            uint64_t deadline = deadline_for(ns);
            t->wait = WAIT_SLEEP;
            while (k->state == KS_RUNNING && thread_sleep(k, t, deadline)) {}
            t->wait = WAIT_NONE;
        }
        return k->state == KS_RUNNING;
    }
    case 0x0C: {   /* GetThreadPriority: r1 handle */
        kthread *th = get_thread(k, t, c->r[1]);
        if (!th) { rc = RC_INVALID_HANDLE; break; }
        c->r[1] = (uint32_t)th->prio;
        break;
    }
    case 0x0D: {   /* SetThreadPriority: r0 handle, r1 priority */
        kthread *th = get_thread(k, t, c->r[0]);
        if (!th) { rc = RC_INVALID_HANDLE; break; }
        th->prio = (int32_t)c->r[1];
        break;
    }
    case 0x0E: {   /* GetThreadCoreMask: r2 handle -> r1 core, r2:r3 mask */
        kthread *th = get_thread(k, t, c->r[2]);
        if (!th) { rc = RC_INVALID_HANDLE; break; }
        c->r[1] = (uint32_t)th->core;
        c->r[2] = 0xF;
        c->r[3] = 0;
        break;
    }
    case 0x0F: {   /* SetThreadCoreMask: r0 handle, r1 core */
        kthread *th = get_thread(k, t, c->r[0]);
        if (!th) { rc = RC_INVALID_HANDLE; break; }
        if ((int32_t)c->r[1] >= 0) th->core = (int32_t)c->r[1];
        break;
    }
    case 0x10: c->r[0] = (uint32_t)(t->core >= 0 ? t->core : 0); return true;   /* GetCurrentProcessorNumber */
    case 0x11: case 0x12: case 0x17: {   /* SignalEvent ClearEvent ResetSignal */
        kevent *e = kernel_handle_get(k, c->r[0], KO_EVENT);
        if (!e) { rc = RC_INVALID_HANDLE; break; }
        if (n == 0x11) kevent_signal(e);
        else e->signaled = false;
        break;
    }
    case 0x13: rc = svc_map_shared_memory(k, c); break;
    case 0x14: {   /* UnmapSharedMemory */
        kshmem *m = kernel_handle_get(k, c->r[0], KO_SHMEM);
        if (!m || m->addr != c->r[1]) { rc = RC_INVALID_HANDLE; break; }
        memcpy(m->own, m->data, m->size);
        m->data = m->own;
        mem_unmap(m->addr, (m->size + MEM_PAGE - 1) & ~(MEM_PAGE - 1));
        m->addr = 0;
        break;
    }
    case 0x15: {   /* CreateTransferMemory: r1 address, r2 size, r3 permission -> r1 handle */
        if ((c->r[1] | c->r[2]) & (MEM_PAGE - 1) || !mem_ok(c->r[1], c->r[2], MEM_R)) { rc = RC_INVALID_ADDRESS; break; }
        if (!(c->r[1] = kernel_handle_new(k, KO_OTHER, NULL))) rc = RC_OUT_OF_RESOURCE;
        break;
    }
    case 0x16: if (!kernel_handle_close(k, c->r[0])) rc = RC_INVALID_HANDLE; break;   /* CloseHandle */
    case 0x18: rc = svc_wait_synchronization(k, t); break;
    case 0x19: {   /* CancelSynchronization: r0 thread handle. Its wait ends with "cancelled", or its next one does. */
        kthread *th = get_thread(k, t, c->r[0]);
        if (!th) { rc = RC_INVALID_HANDLE; break; }
        th->cancelled = true;
        if (th->wait == WAIT_SYNC) kwake(k, th);
        break;
    }
    case 0x1A: rc = svc_arbitrate_lock(k, t); break;
    case 0x1B:   /* ArbitrateUnlock: r0 mutex address */
        if (c->r[0] & 3 || !mem_ok(c->r[0], 4, MEM_R | MEM_W)) { rc = RC_INVALID_ADDRESS; break; }
        mutex_release(k, c->r[0]);
        break;
    case 0x1C: rc = svc_wait_key(k, t); break;
    case 0x1D: svc_signal_key(k, t); return true;   /* SignalProcessWideKey: no result */
    case 0x1E: set64(c, 0, c->ticks()); return true;   /* GetSystemTick */
    case 0x1F: {   /* ConnectToNamedPort */
        char name[16];
        if (!guest_string(c->r[1], 12, name, sizeof name)) { rc = RC_INVALID_ADDRESS; break; }
        rc = ipc_connect_named_port(k, name, &c->r[1]);
        break;
    }
    case 0x21:   /* SendSyncRequest */
        rc = ipc_send_sync_request(k, c->r[0], c->tpidruro);
        break;
    case 0x25: {   /* GetThreadId: r1 handle -> r1:r2 */
        kthread *th = get_thread(k, t, c->r[1]);
        if (!th) { rc = RC_INVALID_HANDLE; break; }
        set64(c, 1, th->id);
        break;
    }
    case 0x26: {
        char info[64] = "";
        loader_describe(&k->img, c->pc - 4, where, sizeof where);
        if (c->r[2] >= 4 && mem_ok(c->r[1], 4, MEM_R))
            snprintf(info, sizeof info, ", info 0x%08X", mem_rd32(c->r[1]));
        k->stop_thread = t;
        kernel_stop(k, KS_BREAK, "the game called svcBreak (reason 0x%X%s) at %s", c->r[0], info, where);
        return false;
    }
    case 0x27: {   /* OutputDebugString */
        char s[512];
        if (guest_string(c->r[0], c->r[1], s, sizeof s))
            LOGI(SUB_HOS, "game: %s", s);
        break;
    }
    case 0x29: rc = svc_get_info(k, c); break;
    case 0x2A: case 0x2B: case 0x5F: break;   /* data cache flushes: host caches are coherent */
    default:
        loader_describe(&k->img, c->pc - 4, where, sizeof where);
        k->stop_thread = t;
        kernel_stop(k, KS_UNWRITTEN, "supervisor call 0x%02X isn't written yet (from %s)", n, where);
        return false;
    }
    c->r[0] = rc;
    if (k->state != KS_RUNNING && !k->stop_thread)
        k->stop_thread = t;
    return k->state == KS_RUNNING;
}

/* Development (PEN_PROFILE_SVC): calls, time inside and time waiting for the kernel lock, per
   supervisor call and replaced function; the busiest logged every 10 s. Kernel lock held. */
static struct { uint64_t n, ns, wait; } prof[0x100 + HLE_MAX];
static uint64_t prof_since;
static volatile uint64_t prof_fast_polls, prof_fast_sleeps, prof_fast_signals;   /* answered without the lock (racy counts) */

static void prof_log(void)
{
    uint64_t now = pen_now_ns();
    int order[24], m = 0;
    if (!prof_since) prof_since = now;
    if (now - prof_since < 10000000000ull) return;
    for (int i = 0; i < (int)(sizeof prof / sizeof *prof); i++) {
        int j;
        if (!prof[i].n) continue;
        for (j = m; j > 0 && prof[order[j - 1]].ns + prof[order[j - 1]].wait < prof[i].ns + prof[i].wait; j--)
            if (j < 24) order[j] = order[j - 1];
        if (j < 24) order[j] = i;
        if (m < 24) m++;
    }
    LOGI(SUB_HOS, "supervisor calls over %.1f s (by time inside + waiting for the lock):", (now - prof_since) / 1e9);
    for (int j = 0; j < m; j++) {
        int i = order[j];
        const char *name = i >= 0x100 ? hle_entry_name((uint32_t)(i - 0x100)) : NULL;
        char svc[16];
        if (i < 0x100) snprintf(svc, sizeof svc, "svc 0x%02X", i);
        LOGI(SUB_HOS, "  %-48s %8llu calls %8.1f ms inside %8.1f ms waiting", name ? name : svc, (unsigned long long)prof[i].n,
             prof[i].ns / 1e6, prof[i].wait / 1e6);
    }
    LOGI(SUB_HOS, "  answered without the lock: %llu polls (%llu of them slept 0.1 ms), %llu signals with no waiter",
         (unsigned long long)prof_fast_polls, (unsigned long long)prof_fast_sleeps, (unsigned long long)prof_fast_signals);
    prof_fast_polls = prof_fast_sleeps = prof_fast_signals = 0;
    memset(prof, 0, sizeof prof);
    prof_since = now;
}

static void thread_main(void *p)
{
    kthread *t = p;
    kernel *k = t->k;
    bool is_main = t == k->threads[0];
    if (profile_svc) LOGI(SUB_HOS, "guest thread %llx runs on host thread %llu", (unsigned long long)t->id, (unsigned long long)pen_thread_os_id());
    while (k->state == KS_RUNNING) {
        a32_stop s;
        char where[200];
        if (k->det) {
            pen_mutex_lock(&k->lock);
            det_wait_token(k, t);
            if (k->state != KS_RUNNING) {
                pen_mutex_unlock(&k->lock);
                break;
            }
            if (t->det_left <= 0)
                t->det_left = det_slice;
            pen_mutex_unlock(&k->lock);
            s = a32_run(&t->cpu, (uint64_t)t->det_left);
        } else {
            s = a32_run(&t->cpu, SLICE);
        }
        if (s == A32_OK || s == A32_HALT) {
            pen_mutex_lock(&k->lock);
            if (k->det) {   /* the slice is used up: the clock catches up, timers run, the token moves on */
                det_account(k, t);
                if (t->det_left <= 0 && k->token == t) {
                    det_tick(k);
                    det_pick(k, t);
                }
            }
            if (is_main && k->max_steps && t->cpu.steps >= k->max_steps) {
                k->stop_thread = t;
                kernel_stop(k, KS_STEP_LIMIT, "stopped after %llu main-thread instructions", (unsigned long long)t->cpu.steps);
            }
            pen_mutex_unlock(&k->lock);
            continue;
        }
        if (s == A32_SVC && !k->det && !k->trace_svc && signal_fast(t)) {
            if (profile_svc) prof_fast_signals++;
            continue;
        }
        if (s == A32_SVC && !k->det && !k->trace_svc && poll_fast(k, t)) {
            /* The game spins until another thread is done: polls less than 50 us apart sleep 100 us
               (at most that much later to notice), which frees the host core the spin kept busy;
               otherwise the threads it waits for get the core first. */
            uint64_t now = pen_now_ns();
            if (profile_svc) prof_fast_polls++;
            if (now - t->poll_last_ns < 50000) {
                if (profile_svc) prof_fast_sleeps++;
                pen_sleep_ns(100000);
            } else {
                pen_yield();
            }
            t->poll_last_ns = pen_now_ns();
            continue;
        }
        {
            uint64_t w0 = profile_svc ? pen_now_ns() : 0, w1;
            pen_mutex_lock(&k->lock);
            w1 = profile_svc ? pen_now_ns() : 0;
            if (profile_svc && s == A32_SVC) {
                uint32_t n = t->cpu.svc_imm, i = n >= HLE_SVC_BASE ? 0x100 + (n - HLE_SVC_BASE) : n & 0xFF;
                if (i < sizeof prof / sizeof *prof) prof[i].wait += w1 - w0;
            }
        }
        if (k->dock_request) applet_take_dock_request(k);
        if (s == A32_SVC) {
            bool go_on;
            uint32_t n = t->cpu.svc_imm, pi = n >= HLE_SVC_BASE ? 0x100 + (n - HLE_SVC_BASE) : n & 0xFF;
            uint64_t p0 = profile_svc ? pen_now_ns() : 0;
            t->in_svc = t->cpu.svc_imm + 1;
            go_on = dispatch_svc(k, t);
            t->in_svc = 0;
            if (profile_svc && pi < sizeof prof / sizeof *prof) {
                prof[pi].n++;
                prof[pi].ns += pen_now_ns() - p0;
                prof_log();
            }
            if (k->det && go_on && k->token == t) {
                det_account(k, t);
                if (t->det_left <= 0) {
                    det_tick(k);
                    det_pick(k, t);
                }
            }
            pen_mutex_unlock(&k->lock);
            if (!go_on)
                break;
            continue;
        }
        loader_describe(&k->img, t->cpu.pc, where, sizeof where);
        k->stop_thread = t;
        if (s == A32_FAULT)
            kernel_stop(k, KS_CPU_STOP, "bad memory access at 0x%08X by %s (instruction %08X)", t->cpu.fault_addr, where,
                        t->cpu.stop_insn);
        else if (t->cpu.thumb)
            kernel_stop(k, KS_CPU_STOP, "Thumb code reached at %s (%04X): Thumb isn't interpreted yet", where, t->cpu.stop_insn);
        else
            kernel_stop(k, KS_CPU_STOP, "%s %08X at %s", a32_stop_name(s), t->cpu.stop_insn, where);
        pen_mutex_unlock(&k->lock);
        break;
    }
    pen_mutex_lock(&k->lock);
    if (!t->exited) {
        t->exited = true;
        wake_sync_waiters(k);
    }
    if (k->det && k->token == t) {
        det_account(k, t);
        det_pick(k, t);
    }
    if (is_main && k->state == KS_RUNNING)
        kernel_stop(k, KS_EXITED, "the main thread ended");
    kevent_unref(t->poll_event);
    t->poll_event = NULL;
    pen_mutex_unlock(&k->lock);
}

void kernel_start(kernel *k, uint64_t max_steps)
{
    k->max_steps = max_steps;
    profile_svc = getenv("PEN_PROFILE_SVC") != NULL;
    pen_mutex_lock(&k->lock);
    if (k->det) {
        if (getenv("PEN_DET_SLICE") && atoi(getenv("PEN_DET_SLICE")) > 0) det_slice = atoi(getenv("PEN_DET_SLICE"));
        k->threads[0]->det_left = det_slice;
        LOGI(SUB_HOS, "deterministic mode: one guest thread at a time, %d instructions a turn, a virtual clock", det_slice);
        k->token = k->threads[0];
        k->slice_base = k->threads[0]->cpu.steps;
    }
    if (!thread_start(k, k->threads[0]))
        kernel_stop(k, KS_CPU_STOP, "can't start the main thread");
    pen_mutex_unlock(&k->lock);
}

kernel_state kernel_join(kernel *k)
{
    pen_mutex_lock(&k->lock);
    while (k->state == KS_RUNNING)
        pen_cond_wait(&k->stopped, &k->lock);
    pen_mutex_unlock(&k->lock);
    for (int i = 0; i < k->nthreads; i++)
        if (k->threads[i]->started)
            pen_thread_join(k->threads[i]->host);
    return k->state;
}

void kernel_request_stop(kernel *k, const char *why)
{
    pen_mutex_lock(&k->lock);
    kernel_stop(k, KS_EXITED, "%s", why);
    pen_mutex_unlock(&k->lock);
}

/* One handle a thread waits on, for the report: "event <name> (signaled)", "thread 5a (exited)". */
static void describe_handle(kernel *k, uint32_t h, char *out, size_t cap)
{
    uint32_t i = h - KERNEL_HANDLE_BASE;
    if (h == HANDLE_CURRENT_THREAD || i >= KERNEL_MAX_HANDLES) {
        snprintf(out, cap, "%08X", h);
    } else if (k->handles[i].type == KO_EVENT) {
        const kevent *e = k->handles[i].ptr;
        snprintf(out, cap, "event %s%s", e->name ? e->name : "?", e->signaled ? " (signaled)" : "");
    } else if (k->handles[i].type == KO_THREAD) {
        const kthread *th = k->handles[i].ptr;
        snprintf(out, cap, "thread %llx%s", (unsigned long long)th->id, th->exited ? " (exited)" : "");
    } else {
        snprintf(out, cap, "%08X (type %d)", h, k->handles[i].type);
    }
}

void kernel_log_threads(kernel *k, const char *why)
{
    static const char *const waits[] = {"running", "WaitSynchronization", "a mutex", "a condition variable", "sleeping"};
    static uint64_t last[KERNEL_MAX_THREADS];
    LOGW(SUB_HOS, "%s: %d game threads (state, the call in progress, steps since the last report)", why, k->nthreads);
    for (int i = 0; i < k->nthreads; i++) {
        const kthread *t = k->threads[i];
        const a32_cpu *c = &t->cpu;
        char at[200], from[200], what[600] = "", call[32];
        uint32_t svc = t->in_svc;
        int wait = t->wait;
        uint64_t steps = c->steps, delta = steps - last[i];
        size_t n = 0;
        last[i] = steps;
        if (t->exited || !t->started) {
            LOGW(SUB_HOS, "  thread %llx: %s", (unsigned long long)t->id, t->exited ? "exited" : "not started");
            continue;
        }
        loader_describe(&k->img, c->pc, at, sizeof at);
        loader_describe(&k->img, c->r[14], from, sizeof from);
        if (wait == WAIT_SYNC && c->r[2] <= 0x40 && mem_ok(c->r[1], c->r[2] * 4, MEM_R)) {
            for (uint32_t h = 0; h < c->r[2] && n < sizeof what - 80; h++) {
                char d[160];
                describe_handle(k, mem_rd32(c->r[1] + h * 4), d, sizeof d);
                n += (size_t)snprintf(what + n, sizeof what - n, "%s%s", h ? ", " : " on ", d);
            }
        } else if (wait == WAIT_LOCK || wait == WAIT_CONDVAR) {
            snprintf(what, sizeof what, " at %08X (word %08X)", t->wait_addr,
                     mem_ok(t->wait_addr, 4, MEM_R) ? mem_rd32(t->wait_addr) : 0);
        } else if (svc == 0x21 + 1) {
            const char *s = ipc_session_name(k, c->r[0]);
            snprintf(what, sizeof what, " to %s", s ? s : "?");
        }
        if (!svc)
            snprintf(call, sizeof call, "no call");
        else if (svc - 1 >= HLE_SVC_BASE)
            snprintf(call, sizeof call, "a replaced function");
        else
            snprintf(call, sizeof call, "svc 0x%02X", svc - 1);
        LOGW(SUB_HOS, "  thread %llx (priority %d): %s%s, %s, pc %s, lr %s, %llu steps", (unsigned long long)t->id, t->prio,
             wait >= 0 && wait < 5 ? waits[wait] : "?", what, call, at, from, (unsigned long long)delta);
        if (t->hook_depth > 0) {
            loader_describe(&k->img, t->hook_lr[t->hook_depth - 1], from, sizeof from);
            LOGW(SUB_HOS, "    inside a replaced function called from %s", from);
        }
    }
}

kernel_state kernel_run(kernel *k, uint64_t max_steps)
{
    kernel_start(k, max_steps);
    return kernel_join(k);
}
