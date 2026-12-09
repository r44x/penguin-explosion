/* Host threads, mutexes and condition variables (Win32 or POSIX), and a monotonic clock. */
#ifndef PEN_CORE_THREAD_H
#define PEN_CORE_THREAD_H

#include <stdbool.h>
#include <stdint.h>

#ifdef _WIN32
typedef struct { void *p; } pen_mutex;          /* SRWLOCK */
typedef struct { void *p; } pen_cond;           /* CONDITION_VARIABLE */
typedef void *pen_thread;
#else
#include <pthread.h>
typedef pthread_mutex_t pen_mutex;
typedef pthread_cond_t pen_cond;
typedef pthread_t pen_thread;
#endif

void pen_mutex_init(pen_mutex *m);
void pen_mutex_lock(pen_mutex *m);
void pen_mutex_unlock(pen_mutex *m);
void pen_cond_init(pen_cond *c);
void pen_cond_wait(pen_cond *c, pen_mutex *m);
/* false on timeout */
bool pen_cond_wait_ns(pen_cond *c, pen_mutex *m, uint64_t ns);
void pen_cond_signal(pen_cond *c);
void pen_cond_broadcast(pen_cond *c);

bool pen_thread_start(pen_thread *t, void (*fn)(void *), void *arg, const char *name);
void pen_thread_join(pen_thread t);
void pen_sleep_ns(uint64_t ns);
void pen_yield(void);
/* The OS's id for the calling thread (development: matching profiles to threads). */
uint64_t pen_thread_os_id(void);
/* Monotonic nanoseconds since the first call. */
uint64_t pen_now_ns(void);

#endif
