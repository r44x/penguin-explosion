/* Small services: apm (performance mode), set (language and region). */
#include "core/log.h"
#include "hos/services/common.h"

#include <stdio.h>

/* ---- apm ---- */

static uint32_t apm_session(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    case 0: return 0;                                  /* SetPerformanceConfiguration */
    case 1:                                            /* GetPerformanceConfiguration */
        ipc_out_u32(r, ipc_in_u32(r, 0) ? 0x92220008u : 0x92220007u);   /* docked / handheld defaults */
        return 0;
    default: (void)self; return ipc_unwritten(r);
    }
}

static uint32_t apm_handle(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    case 0: out_iface(r, "apm::ISession", apm_session); return 0;   /* OpenSession */
    case 1: ipc_out_u32(r, r->k->cfg.docked ? 1 : 0); return 0;     /* GetPerformanceMode */
    case 6: ipc_out_u32(r, 0); return 0;                            /* IsCpuOverclockEnabled */
    default: (void)self; return ipc_unwritten(r);
    }
}

hos_object *service_apm(struct kernel *k, const char *name)
{
    (void)k;
    (void)name;
    return ipc_object_new("apm", apm_handle, NULL);
}

/* ---- set ---- */

static uint32_t set_handle(hos_object *self, ipc_req *r)
{
    /* languages the system offers (all of them; the game picks from its own list) */
    static const uint32_t langs[] = {1, 12, 0, 2, 13, 3, 4, 5, 14, 8, 9, 17, 10, 7, 15, 16};
    const uint32_t nlang = sizeof langs / sizeof *langs;
    switch (r->cmd) {
    case 0: ipc_out_u64(r, language_code(r->k->cfg.language)); return 0;   /* GetLanguageCode */
    case 1: case 5: {   /* GetAvailableLanguageCodes(2) */
        const ipc_buffer *b = out_buf(r);
        uint32_t n = 0;
        for (uint32_t i = 0; b && i < nlang && (i + 1) * 8 <= b->size; i++, n++) {
            uint64_t code = language_code(langs[i]);
            buf_write(&(ipc_buffer){b->addr + i * 8, 8}, &code, 8);
        }
        ipc_out_u32(r, n);
        return 0;
    }
    case 2: ipc_out_u64(r, language_code(ipc_in_u32(r, 0))); return 0;    /* MakeLanguageCode */
    case 3: case 6: ipc_out_u32(r, nlang); return 0;                        /* GetAvailableLanguageCodeCount(2) */
    case 4: ipc_out_u32(r, 1); return 0;                                     /* GetRegionCode: USA */
    case 8: ipc_out_u32(r, 0); return 0;                                     /* GetQuestFlag */
    default: (void)self; return ipc_unwritten(r);
    }
}

hos_object *service_set(struct kernel *k, const char *name)
{
    (void)k;
    (void)name;
    return ipc_object_new("set", set_handle, NULL);
}

/* ---- aoc:u (add-on content): none ---- */

static uint32_t aoc_handle(hos_object *self, ipc_req *r)
{
    static kevent *changed;
    switch (r->cmd) {
    case 0: case 2: ipc_out_u32(r, 0); return 0;                         /* CountAddOnContent */
    case 1: case 3: ipc_out_u32(r, 0); return 0;                         /* ListAddOnContent */
    case 5: ipc_out_u64(r, r->k->cfg.title_id + 0x1000); return 0;       /* GetAddOnContentBaseId */
    case 7: return 0;                                                    /* PrepareAddOnContent */
    case 8:                                                              /* GetAddOnContentListChangedEvent */
        if (!changed) changed = kevent_new("aoc list changed");
        ipc_out_copy_handle(r, kernel_event_handle(r->k, changed));
        return 0;
    default: (void)self; return ipc_unwritten(r);
    }
}

hos_object *service_aoc(struct kernel *k, const char *name)
{
    (void)k;
    (void)name;
    return ipc_object_new("aoc:u", aoc_handle, NULL);
}

/* ---- time ---- */

#include <time.h>

static const uint8_t steady_uuid[16] = {0x70, 0x65, 0x6E, 0x67, 0x75, 0x69, 0x6E, 0x2D, 0x73, 0x74, 0x65, 0x61, 0x64, 0x79, 0x00, 0x01};
static int64_t clock_offset;   /* posix time - steady seconds */

static int64_t steady_seconds(void) { return (int64_t)(kernel_now_ns() / 1000000000u); }

/* Deterministic mode: the calendar starts at 2026-11-27 12:00 UTC, whatever the host's date and zone. */
#define DETERMINISTIC_POSIX_TIME 1795780800

static void out_steady_point(ipc_req *r)
{
    ipc_out_u64(r, (uint64_t)steady_seconds());
    ipc_out_bytes(r, steady_uuid, 16);
}

static uint32_t system_clock(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    case 0: ipc_out_u64(r, (uint64_t)(clock_offset + steady_seconds())); return 0;   /* GetCurrentTime */
    case 1: return 0;                                                               /* SetCurrentTime */
    case 2:                                                                         /* GetSystemClockContext */
        ipc_out_u64(r, (uint64_t)clock_offset);
        ipc_out_u64(r, 0);
        ipc_out_bytes(r, steady_uuid, 16);
        return 0;
    case 3: return 0;                                                               /* SetSystemClockContext */
    case 4: ipc_out_u32(r, 1); return 0;                                            /* IsSystemClockInitialized */
    default: (void)self; return ipc_unwritten(r);
    }
}

static uint32_t steady_clock(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    case 0: out_steady_point(r); return 0;                 /* GetCurrentTimePoint */
    case 2: ipc_out_u64(r, 0); return 0;                   /* GetTestOffset */
    case 100: ipc_out_u64(r, (uint64_t)(clock_offset + steady_seconds())); return 0;   /* GetRtcValue */
    case 200: ipc_out_u64(r, 0); return 0;                 /* GetInternalOffset */
    default: (void)self; return ipc_unwritten(r);
    }
}

/* CalendarTime (8 bytes) + CalendarAdditionalInfo (0x18 bytes) for a posix time, local time. */
static void out_calendar(ipc_req *r, int64_t t)
{
    time_t tt = (time_t)t;
    struct tm lt, gt;
    uint8_t cal[8], info[0x18];
    int32_t offset;
#ifdef _WIN32
    localtime_s(&lt, &tt);
    gmtime_s(&gt, &tt);
#else
    localtime_r(&tt, &lt);
    gmtime_r(&tt, &gt);
#endif
    if (kernel_is_deterministic()) lt = gt;   /* the host's time zone stays out of it */
    {
        int64_t l = (int64_t)lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec + (int64_t)lt.tm_yday * 86400;
        int64_t g = (int64_t)gt.tm_hour * 3600 + gt.tm_min * 60 + gt.tm_sec + (int64_t)gt.tm_yday * 86400;
        if (lt.tm_year != gt.tm_year) l += (lt.tm_year > gt.tm_year ? 1 : -1) * 365 * 86400;
        offset = (int32_t)(l - g);
    }
    memset(cal, 0, sizeof cal);
    memset(info, 0, sizeof info);
    {
        int16_t year = (int16_t)(lt.tm_year + 1900);
        memcpy(cal, &year, 2);
    }
    cal[2] = (uint8_t)(lt.tm_mon + 1);
    cal[3] = (uint8_t)lt.tm_mday;
    cal[4] = (uint8_t)lt.tm_hour;
    cal[5] = (uint8_t)lt.tm_min;
    cal[6] = (uint8_t)lt.tm_sec;
    memcpy(info, &(uint32_t){(uint32_t)lt.tm_wday}, 4);
    memcpy(info + 4, &(uint32_t){(uint32_t)lt.tm_yday}, 4);
    memcpy(info + 8, "UTC", 3);
    memcpy(info + 0x10, &(uint32_t){lt.tm_isdst > 0 ? 1u : 0u}, 4);
    memcpy(info + 0x14, &offset, 4);
    ipc_out_bytes(r, cal, 8);
    ipc_out_bytes(r, info, 0x18);
}

static uint32_t timezone_service(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    case 0: {   /* GetDeviceLocationName */
        char name[0x24] = "UTC";
        ipc_out_bytes(r, name, sizeof name);
        return 0;
    }
    case 100: case 101:   /* ToCalendarTime(WithMyRule)(s64 posix) */
        out_calendar(r, (int64_t)ipc_in_u64(r, 0));
        return 0;
    default: (void)self; return ipc_unwritten(r);
    }
}

static kshmem *time_shmem;

static void fill_time_shmem(void)
{
    uint8_t *p = time_shmem->data;
    /* steady clock context at 0x00: counter, then context[0] = {internal offset (ns), uuid} */
    memset(p, 0, 0x1000);
    memcpy(p + 0x08 + 8, steady_uuid, 16);
    memcpy(p + 0x08 + 0x18 + 8, steady_uuid, 16);
    /* local (0x38) and network (0x80) system clock contexts: counter, then {offset, {time point, uuid}} x2 */
    for (int base = 0x38; base <= 0x80; base += 0x48) {
        for (int i = 0; i < 2; i++) {
            uint8_t *c = p + base + 8 + i * 0x20;
            memcpy(c, &clock_offset, 8);
            memcpy(c + 0x10, steady_uuid, 16);
        }
    }
    /* automatic correction (0xC8): false */
}

static uint32_t time_handle(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    case 0: case 1: case 4: case 5: out_iface(r, "time::ISystemClock", system_clock); return 0;
    case 2: out_iface(r, "time::ISteadyClock", steady_clock); return 0;
    case 3: out_iface(r, "time::ITimeZoneService", timezone_service); return 0;
    case 20:   /* GetSharedMemoryNativeHandle */
        if (!time_shmem && (time_shmem = kshmem_new("time", 0x1000)) != NULL)
            fill_time_shmem();
        if (!time_shmem) return RC_OUT_OF_MEMORY;
        ipc_out_copy_handle(r, kernel_shmem_handle(r->k, time_shmem));
        return 0;
    case 100: ipc_out_u32(r, 0); return 0;   /* IsStandardUserSystemClockAutomaticCorrectionEnabled */
    case 300: ipc_out_u64(r, (uint64_t)clock_offset); return 0;   /* CalculateMonotonicSystemClockBaseTimePoint */
    default: (void)self; return ipc_unwritten(r);
    }
}

hos_object *service_time(struct kernel *k, const char *name)
{
    (void)k;
    if (!clock_offset)
        clock_offset = (kernel_is_deterministic() ? DETERMINISTIC_POSIX_TIME : (int64_t)time(NULL)) - steady_seconds();
    return ipc_object_new(name[5] == 'a' ? "time:a" : name[5] == 's' ? "time:s" : "time:u", time_handle, NULL);
}

/* ---- acc:u0: one automatic user ---- */

static const uint64_t user_id[2] = {0x6E6975676E6550ull, 0x0000000000000001ull};   /* "Penguin", 1 */

static void out_profile_base(ipc_req *r)
{
    uint8_t base[0x38];
    memset(base, 0, sizeof base);
    memcpy(base, user_id, 16);
    snprintf((char *)base + 0x18, 0x20, "%s", r->k->cfg.nickname[0] ? r->k->cfg.nickname : "Player");
    ipc_out_bytes(r, base, sizeof base);
}

static uint32_t profile_handle(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    case 0: {   /* Get: ProfileBase + UserData (C buffer, 0x80) */
        const ipc_buffer *b = out_buf(r);
        uint8_t data[0x80];
        memset(data, 0, sizeof data);
        if (b) buf_write(b, data, sizeof data);
        out_profile_base(r);
        return 0;
    }
    case 1: out_profile_base(r); return 0;   /* GetBase */
    case 10: ipc_out_u32(r, 0); return 0;    /* GetImageSize: no picture */
    case 11: ipc_out_u32(r, 0); return 0;    /* LoadImage */
    default: (void)self; return ipc_unwritten(r);
    }
}

static uint32_t baas_manager(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    case 0: return 0;                                   /* CheckAvailability */
    case 1: ipc_out_u64(r, user_id[0]); return 0;       /* GetAccountId */
    default: (void)self; return ipc_unwritten(r);
    }
}

static uint32_t acc_handle(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    case 0: ipc_out_u32(r, 1); return 0;   /* GetUserCount */
    case 1:                                 /* GetUserExistence */
        ipc_out_u32(r, ipc_in_u64(r, 0) == user_id[0] && ipc_in_u64(r, 8) == user_id[1]);
        return 0;
    case 2: case 3: {   /* ListAllUsers / ListOpenUsers */
        const ipc_buffer *b = out_buf(r);
        if (b) {
            uint8_t ids[16 * 8];
            memset(ids, 0, sizeof ids);
            memcpy(ids, user_id, 16);
            buf_write(b, ids, b->size < sizeof ids ? b->size : sizeof ids);
        }
        return 0;
    }
    case 4: case 51:   /* GetLastOpenedUser / TrySelectUserWithoutInteraction */
        ipc_out_bytes(r, user_id, 16);
        return 0;
    case 5: out_iface(r, "acc::IProfile", profile_handle); return 0;   /* GetProfile */
    case 50: ipc_out_u32(r, 0); return 0;   /* IsUserRegistrationRequestPermitted */
    case 100: case 140: case 150: return 0; /* InitializeApplicationInfo */
    case 101: out_iface(r, "acc::IManagerForApplication", baas_manager); return 0;
    case 110: case 111: return 0;           /* Store/ClearSaveDataThumbnail */
    default: (void)self; return ipc_unwritten(r);
    }
}

hos_object *service_acc(struct kernel *k, const char *name)
{
    (void)k;
    (void)name;
    return ipc_object_new("acc:u0", acc_handle, NULL);
}

/* ---- pctl (parental controls): no restrictions ---- */

static uint32_t pctl_service(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    case 1: case 1001: case 1002: case 1003: case 1004: case 1006: case 1013: case 1018: case 1201: case 1403: case 1451:
    case 1452: case 1453:
        return 0;                               /* Initialize, permission checks: allowed */
    case 1031: ipc_out_u32(r, 0); return 0;     /* IsRestrictionEnabled */
    case 1032: ipc_out_u32(r, 0); return 0;     /* GetSafetyLevel */
    case 1456: ipc_out_u32(r, 0); return 0;     /* GetPlayTimerSettings... no timer */
    default: (void)self; return ipc_unwritten(r);
    }
}

static uint32_t pctl_handle(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    case 0: case 1: out_iface(r, "pctl::IParentalControlService", pctl_service); return 0;
    default: (void)self; return ipc_unwritten(r);
    }
}

hos_object *service_pctl(struct kernel *k, const char *name)
{
    (void)k;
    (void)name;
    return ipc_object_new("pctl", pctl_handle, NULL);
}
