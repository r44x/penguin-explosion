/* Logging: human-readable penguin.log + machine-readable penguin.jsonl (one JSON object per line).
 * The previous run's files are kept as *.1. Not thread-safe yet. */
#ifndef PEN_CORE_LOG_H
#define PEN_CORE_LOG_H

#include <stdbool.h>
#include <stdio.h>   /* on MinGW, defines __MINGW_PRINTF_FORMAT */

typedef enum { LOG_ERROR, LOG_WARN, LOG_INFO, LOG_DEBUG, LOG_TRACE } log_level;

/* Subsystems for --trace=... ; LOG_TRACE messages print only if their subsystem is enabled. */
typedef enum {
    SUB_CORE, SUB_FILES, SUB_LAUNCHER, SUB_CPU, SUB_GPU, SUB_AUDIO,
    SUB_INPUT, SUB_HOS, SUB_IPC, SUB_COUNT
} log_subsys;

bool log_open(const char *dir);          /* rotates and opens files in dir */
void log_close(void);
void log_set_level(log_level lvl);
void log_set_echo(bool to_stderr);
bool log_enable_traces(const char *csv); /* "cpu,disc" or "all"; false on unknown name */
bool log_trace_on(log_subsys s);

#if defined(__MINGW_PRINTF_FORMAT)   /* MinGW: printf as its C99 stdio (gnu_printf), not Windows' */
#define PEN_PRINTF(a, b) __attribute__((format(__MINGW_PRINTF_FORMAT, a, b)))
#elif defined(__GNUC__) || defined(__clang__)
#define PEN_PRINTF(a, b) __attribute__((format(printf, a, b)))
#else
#define PEN_PRINTF(a, b)
#endif

void log_msg(log_level lvl, log_subsys s, const char *fmt, ...) PEN_PRINTF(3, 4);

#define LOGE(s, ...) log_msg(LOG_ERROR, s, __VA_ARGS__)
#define LOGW(s, ...) log_msg(LOG_WARN, s, __VA_ARGS__)
#define LOGI(s, ...) log_msg(LOG_INFO, s, __VA_ARGS__)
#define LOGD(s, ...) log_msg(LOG_DEBUG, s, __VA_ARGS__)
#define LOGT(s, ...) do { if (log_trace_on(s)) log_msg(LOG_TRACE, s, __VA_ARGS__); } while (0)

#endif
