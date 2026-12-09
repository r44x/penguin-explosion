/* The parts of Horizon (the Switch's OS) the games talk to through supervisor calls: memory,
   threads, synchronisation, handles and IPC. Each guest thread runs on its own host thread;
   supervisor calls run under one kernel lock, which is released while a thread waits. */
#ifndef PEN_HOS_KERNEL_H
#define PEN_HOS_KERNEL_H

#include "core/thread.h"
#include "cpu/a32.h"
#include "hos/loader.h"
#include "hos/web_choices.h"

/* Address-space layout for 32-bit games (address space type 2). */
#define HOS_CODE_BASE 0x00200000u
#define HOS_STACK_REGION 0x10000000u
#define HOS_STACK_REGION_SIZE 0x10000000u
#define HOS_HEAP_REGION 0x20000000u
#define HOS_HEAP_REGION_SIZE 0xD0000000u
#define HOS_ALIAS_REGION 0xF0000000u
#define HOS_ALIAS_REGION_SIZE 0x0FE00000u

/* Result codes (module 1 = kernel) */
#define RC_SUCCESS 0u
#define RC_INVALID_SIZE 0xCA01u
#define RC_INVALID_ADDRESS 0xCC01u
#define RC_INVALID_HANDLE 0xE401u
#define RC_INVALID_ENUM 0xF001u
#define RC_NOT_FOUND 0xF201u
#define RC_TIMEOUT 0xEA01u
#define RC_CANCELLED 0xEC01u
#define RC_OUT_OF_MEMORY 0xD001u
#define RC_OUT_OF_RESOURCE 0xCE01u

#define HANDLE_CURRENT_THREAD 0xFFFF8000u
#define HANDLE_CURRENT_PROCESS 0xFFFF8001u

typedef enum {
    KS_RUNNING,
    KS_EXITED,       /* svcExitProcess */
    KS_BREAK,        /* svcBreak: the game stopped itself (an abort or assertion) */
    KS_CPU_STOP,     /* the interpreter stopped: undefined instruction or fault */
    KS_UNWRITTEN,    /* a supervisor call, service or command that isn't written yet */
    KS_STEP_LIMIT,
} kernel_state;

enum { KO_FREE, KO_SESSION, KO_THREAD, KO_EVENT, KO_SHMEM, KO_OTHER };
#define KERNEL_MAX_HANDLES 2048
#define KERNEL_HANDLE_BASE 0x10000u
#define KERNEL_MAX_THREADS 128

/* Events: services signal them, the game waits on them. */
typedef struct {
    const char *name;
    bool signaled;
    int refs;
} kevent;

/* Shared memory (hid input state, ...): services write through data, which points into the
   game's memory once the game maps it. */
typedef struct {
    const char *name;
    uint32_t size;
    uint32_t addr;          /* where the game mapped it, 0 if not mapped */
    uint8_t *data;
    uint8_t *own;           /* the backing while unmapped */
    int refs;
} kshmem;

/* What the kernel needs to know about the game besides its code. */
typedef struct {
    storage *romfs;         /* the game's RomFS (update applied); not owned */
    uint64_t title_id;
    char save_dir[512];     /* where this game's save data lives (created on demand) */
    uint32_t language;      /* nn::settings::Language: 1 = American English */
    bool docked;
    char nickname[33];      /* the profile's name (UTF-8), "" for the default */
    bool deterministic;     /* one guest thread at a time on a virtual clock (see kernel_now_ns) */
} kernel_config;

enum { WAIT_NONE, WAIT_SYNC, WAIT_LOCK, WAIT_CONDVAR, WAIT_SLEEP };

struct kernel;

typedef struct kthread {
    struct kernel *k;
    a32_cpu cpu;
    uint32_t hist[A32_HIST];
    uint32_t handle;
    uint64_t id;
    int32_t prio, core;
    uint32_t tls;
    bool started, exited;
    pen_thread host;
    pen_cond cv;
    /* waiting (all under the kernel lock) */
    int wait;
    uint32_t wait_addr;     /* lock: the mutex word; condvar: the key */
    uint32_t wait_mutex;    /* condvar: the mutex to take back */
    uint32_t wait_tag;      /* the waiter's own handle, written into the mutex word on hand-over */
    bool woken;
    bool cancelled;         /* CancelSynchronization: the current or next WaitSynchronization ends */
    volatile uint32_t in_svc;   /* the supervisor call in progress + 1 (0 none): for kernel_log_threads */
    kevent *poll_event;     /* the event its last failed zero-timeout poll was on, referenced (kernel.c, poll_fast) */
    uint32_t poll_handle;
    uint64_t poll_last_ns;  /* when it last polled it (a tight spin sleeps a little) */
    /* hooked functions in progress (hle_hook): the caller's return address and first argument */
    uint32_t hook_lr[16], hook_arg[16];
    int hook_depth;
    /* deterministic mode (kernel lock held): runnable, the virtual deadline it sleeps to (0 none),
       whether that deadline woke it, and what is left of its time slice */
    int index;
    bool det_ready, det_timedout;
    uint64_t det_deadline;
    int64_t det_left;
} kthread;

/* Deterministic mode: periodic work on the virtual clock (the audio renderer's frames). Called
   with the kernel lock held, at a point that depends only on the game's own progress. */
typedef void (*ktimer_fn)(void *arg);
#define KERNEL_MAX_TIMERS 4

typedef struct kernel {
    game_image img;
    kernel_config cfg;
    pen_mutex lock;
    pen_cond stopped;
    /* Set by the host without the lock (a game thread can hold it while it waits for the host),
       taken by the kernel at the next supervisor call: 0 none, 1 dock, 2 undock. */
    volatile int dock_request;
    kthread *threads[KERNEL_MAX_THREADS];
    int nthreads;
    kthread *stop_thread;        /* the thread that stopped the process, if one did */
    uint32_t heap_size;
    uint32_t tls_page, tls_next;
    uint64_t svc_count;
    uint64_t max_steps;          /* for the main thread; 0 = no limit */
    volatile kernel_state state;
    char why[256];
    bool trace_svc;
    bool trace_ipc;
    /* deterministic mode: only the thread holding the token runs guest code; the token passes in
       thread order. vtime is the virtual clock (ns): 1 ns per instruction run, and a jump to the
       next deadline when every thread waits. slice_base: the token holder's steps already counted. */
    bool det;
    kthread *token;
    uint64_t vtime, slice_base;
    struct {
        bool on;
        uint64_t period, next;
        ktimer_fn fn;
        void *arg;
    } timers[KERNEL_MAX_TIMERS];
    struct {
        uint8_t type;
        void *ptr;
    } handles[KERNEL_MAX_HANDLES];
} kernel;

/* Handle table (kernel lock held). kernel_handle_new returns 0 when the table is full. */
uint32_t kernel_handle_new(kernel *k, int type, void *ptr);
void *kernel_handle_get(kernel *k, uint32_t h, int type);
bool kernel_handle_close(kernel *k, uint32_t h);

/* Kernel objects (kernel lock held). */
kevent *kevent_new(const char *name);
void kevent_signal(kevent *e);
void kevent_unref(kevent *e);
uint32_t kernel_event_handle(kernel *k, kevent *e);     /* a new handle; adds a reference */
kshmem *kshmem_new(const char *name, uint32_t size);
void kshmem_unref(kshmem *m);
uint32_t kernel_shmem_handle(kernel *k, kshmem *m);
/* Stops the process with a reason (printf-style). Kernel lock held. */
void kernel_stop(kernel *k, kernel_state why, const char *fmt, ...);

/* Maps the address space, loads the ExeFS and prepares the main thread. */
bool kernel_boot(kernel *k, storage *exefs, const kernel_config *cfg, char *msg, size_t cap);
/* Runs the game until it stops (max_steps: main-thread instructions, 0 = no limit). */
kernel_state kernel_run(kernel *k, uint64_t max_steps);
/* The same in two steps, for a caller that keeps its thread (the window's main loop). */
void kernel_start(kernel *k, uint64_t max_steps);
kernel_state kernel_join(kernel *k);
/* Stops the game from outside (the window was closed). Don't call with the kernel lock held. */
void kernel_request_stop(kernel *k, const char *why);

/* Logs every guest thread: where it is, the call it is in and what it waits on (a stall report).
   Reads without the kernel lock: a thread stuck while holding it must not stall the report too. */
void kernel_log_threads(kernel *k, const char *why);
/* Development (PEN_DET_TRACE=<file>): one line per presented frame with the virtual clock and each
   thread's instruction count, to find where two deterministic runs part. */
void kernel_det_trace(unsigned frame);
/* Development (frame stepping): stops the guest's clock (GetSystemTick, the counter) while the game
   is held between frames, so it doesn't see the pause as time passing. */
void kernel_clock_freeze(bool frozen);
/* The guest's time in ns: the host clock, or the virtual clock in deterministic mode. */
uint64_t kernel_now_ns(void);
bool kernel_is_deterministic(void);
/* The kernel lock, for a host wait inside a guest's call (gpu/renderer.c: the main thread replaying
   and showing a frame while the game's render thread waits), so the other guest threads' calls go on
   meanwhile (the sound mixer's clock among them); NULL in deterministic mode, where one thread at a
   time is the point, and before the game starts. */
pen_mutex *kernel_host_wait_lock(void);
/* Deterministic mode, kernel lock held: calls fn every period_ns of virtual time; returns the timer
   (or -1), which kernel_timer_stop ends. */
int kernel_timer_start(kernel *k, uint64_t period_ns, ktimer_fn fn, void *arg);
void kernel_timer_stop(kernel *k, int timer);
/* From the host while the game runs (services/applet.c): docks or undocks the console. Doesn't
   take the kernel lock: the change reaches the game at its next supervisor call. */
void applet_set_docked(kernel *k, bool docked);
/* Kernel lock held: carries out a pending applet_set_docked. */
void applet_take_dock_request(kernel *k);
/* The offline web pages that list choices (hos/web_choices.h: Prinny 1's save slots). With a window
   that can show them (applet_set_host_ui(true), not the deep test), the game waits on the page until
   applet_web_answer; otherwise the page closes at once (or makes the choice PEN_WEB_PICK names). */
void applet_set_host_ui(bool shown);
/* From the window, without waiting on the game: copies the waiting page's choices, if one waits. */
bool applet_web_pending(kernel *k, web_choices *out);
/* From the window: the player's choice on the waiting page, or -1 to close it. */
void applet_web_answer(kernel *k, int choice);
void kernel_shutdown(kernel *k);

#endif
