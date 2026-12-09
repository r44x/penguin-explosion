#include "core/thread.h"

#include <stdlib.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

void pen_mutex_init(pen_mutex *m) { InitializeSRWLock((PSRWLOCK)m); }
void pen_mutex_lock(pen_mutex *m) { AcquireSRWLockExclusive((PSRWLOCK)m); }
void pen_mutex_unlock(pen_mutex *m) { ReleaseSRWLockExclusive((PSRWLOCK)m); }
void pen_cond_init(pen_cond *c) { InitializeConditionVariable((PCONDITION_VARIABLE)c); }
void pen_cond_wait(pen_cond *c, pen_mutex *m) { SleepConditionVariableSRW((PCONDITION_VARIABLE)c, (PSRWLOCK)m, INFINITE, 0); }

/* Rounded up to whole milliseconds (SDL sets the system timer to 1 ms): rounded down, a wait of
   less than 1 ms became 0 and returned at once, so a guest thread sleeping 1.6 ms in a loop spun
   through the last 0.6 ms retaking the kernel lock (28% of a core in Prinny 1, 2026-12-09). */
bool pen_cond_wait_ns(pen_cond *c, pen_mutex *m, uint64_t ns)
{
    uint64_t up = ns / 1000000 + (ns % 1000000 != 0);
    DWORD ms = (DWORD)(up > 0x7FFFFFFF ? 0x7FFFFFFF : up);
    return SleepConditionVariableSRW((PCONDITION_VARIABLE)c, (PSRWLOCK)m, ms, 0) || GetLastError() != ERROR_TIMEOUT;
}

void pen_cond_signal(pen_cond *c) { WakeConditionVariable((PCONDITION_VARIABLE)c); }
void pen_cond_broadcast(pen_cond *c) { WakeAllConditionVariable((PCONDITION_VARIABLE)c); }

typedef struct {
    void (*fn)(void *);
    void *arg;
} start_info;

static DWORD WINAPI thread_entry(LPVOID p)
{
    start_info s = *(start_info *)p;
    free(p);
    s.fn(s.arg);
    return 0;
}

bool pen_thread_start(pen_thread *t, void (*fn)(void *), void *arg, const char *name)
{
    start_info *s = malloc(sizeof *s);
    HANDLE h;
    (void)name;
    if (!s)
        return false;
    s->fn = fn;
    s->arg = arg;
    /* 64 MiB reserved (committed as used): recompiled code nests a C call per guest call */
    h = CreateThread(NULL, 64u << 20, thread_entry, s, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!h) {
        free(s);
        return false;
    }
    *t = h;
    return true;
}

void pen_thread_join(pen_thread t)
{
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
}

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

/* Sleep() rounds up to the system timer tick (up to 15.6 ms): the sound mixer's 5 ms clock overslept
   and mixed half its frames late. A high-resolution waitable timer (Windows 10 1803 and later) keeps
   to the request; Sleep() stays for older systems. One timer per thread. */
void pen_sleep_ns(uint64_t ns)
{
    static _Thread_local HANDLE timer;
    static _Thread_local bool tried;
    LARGE_INTEGER due;
    if (!tried) {
        tried = true;
        timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    }
    due.QuadPart = -(LONGLONG)(ns / 100 ? ns / 100 : 1);   /* relative, in 100 ns */
    if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) {
        WaitForSingleObject(timer, INFINITE);
        return;
    }
    Sleep((DWORD)(ns / 1000000));
}
void pen_yield(void) { SwitchToThread(); }
uint64_t pen_thread_os_id(void) { return GetCurrentThreadId(); }

uint64_t pen_now_ns(void)
{
    static LARGE_INTEGER freq, start;
    LARGE_INTEGER now;
    if (!freq.QuadPart) {
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&start);
    }
    QueryPerformanceCounter(&now);
    return (uint64_t)((now.QuadPart - start.QuadPart) / freq.QuadPart * 1000000000ll +
                      (now.QuadPart - start.QuadPart) % freq.QuadPart * 1000000000ll / freq.QuadPart);
}

#else
#include <errno.h>
#include <sched.h>
#include <time.h>

void pen_mutex_init(pen_mutex *m) { pthread_mutex_init(m, NULL); }
void pen_mutex_lock(pen_mutex *m) { pthread_mutex_lock(m); }
void pen_mutex_unlock(pen_mutex *m) { pthread_mutex_unlock(m); }

void pen_cond_init(pen_cond *c)
{
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(c, &a);
    pthread_condattr_destroy(&a);
}

void pen_cond_wait(pen_cond *c, pen_mutex *m) { pthread_cond_wait(c, m); }

bool pen_cond_wait_ns(pen_cond *c, pen_mutex *m, uint64_t ns)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ns += (uint64_t)ts.tv_nsec;
    ts.tv_sec += (time_t)(ns / 1000000000u);
    ts.tv_nsec = (long)(ns % 1000000000u);
    return pthread_cond_timedwait(c, m, &ts) != ETIMEDOUT;
}

void pen_cond_signal(pen_cond *c) { pthread_cond_signal(c); }
void pen_cond_broadcast(pen_cond *c) { pthread_cond_broadcast(c); }

typedef struct {
    void (*fn)(void *);
    void *arg;
} start_info;

static void *thread_entry(void *p)
{
    start_info s = *(start_info *)p;
    free(p);
    s.fn(s.arg);
    return NULL;
}

bool pen_thread_start(pen_thread *t, void (*fn)(void *), void *arg, const char *name)
{
    start_info *s = malloc(sizeof *s);
    (void)name;
    if (!s)
        return false;
    s->fn = fn;
    s->arg = arg;
    {
        pthread_attr_t a;
        int rc;
        pthread_attr_init(&a);
        pthread_attr_setstacksize(&a, 64u << 20);   /* recompiled code nests a C call per guest call */
        rc = pthread_create(t, &a, thread_entry, s);
        pthread_attr_destroy(&a);
        if (rc != 0) {
            free(s);
            return false;
        }
    }
    return true;
}

void pen_thread_join(pen_thread t) { pthread_join(t, NULL); }

void pen_sleep_ns(uint64_t ns)
{
    struct timespec ts = {(time_t)(ns / 1000000000u), (long)(ns % 1000000000u)};
    nanosleep(&ts, NULL);
}

void pen_yield(void) { sched_yield(); }
uint64_t pen_thread_os_id(void) { return (uint64_t)pthread_self(); }

uint64_t pen_now_ns(void)
{
    static struct timespec start;
    struct timespec now;
    if (!start.tv_sec && !start.tv_nsec)
        clock_gettime(CLOCK_MONOTONIC, &start);
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)(now.tv_sec - start.tv_sec) * 1000000000u + (uint64_t)now.tv_nsec - (uint64_t)start.tv_nsec;
}
#endif
