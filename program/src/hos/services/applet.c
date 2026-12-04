/* appletOE: the application's view of the applet manager (focus, messages, operation mode,
   launch parameters, desired language). */
#include "core/log.h"
#include "hos/services/common.h"
#include "hos/web_choices.h"

#include <stdlib.h>

#define AM_NO_MESSAGE 0x680u        /* module 128, description 3 */
#define AM_NO_DATA_IN_CHANNEL 0x480u

enum { MSG_FOCUS_STATE_CHANGED = 15, MSG_OPERATION_MODE_CHANGED = 30, MSG_PERFORMANCE_MODE_CHANGED = 31 };

/* One applet state per game. */
static struct {
    kevent *msg_event;
    kevent *misc_event;
    kevent *launchable_event;
    uint32_t msgs[16];
    int nmsg;
} am;

static void push_message(uint32_t m)
{
    if (am.nmsg < 16)
        am.msgs[am.nmsg++] = m;
    kevent_signal(am.msg_event);
}

/* The console was docked or undocked (from the in-game menu): the game hears it as it would on the
   console, through the operation and performance mode messages. */
void applet_set_docked(kernel *k, bool docked)
{
    k->dock_request = docked ? 1 : 2;
}

void applet_take_dock_request(kernel *k)
{
    bool docked = k->dock_request == 1;
    k->dock_request = 0;
    if (k->cfg.docked == docked) return;
    k->cfg.docked = docked;
    LOGI(SUB_HOS, "the console is now %s", docked ? "docked" : "handheld");
    if (am.msg_event) {
        push_message(MSG_OPERATION_MODE_CHANGED);
        push_message(MSG_PERFORMANCE_MODE_CHANGED);
    }
}

static uint32_t common_state_getter(hos_object *self, ipc_req *r)
{
    kernel *k = r->k;
    switch (r->cmd) {
    case 0: ipc_out_copy_handle(r, kernel_event_handle(k, am.msg_event)); return 0;   /* GetEventHandle */
    case 1:   /* ReceiveMessage */
        if (!am.nmsg) {
            am.msg_event->signaled = false;
            return AM_NO_MESSAGE;
        }
        ipc_out_u32(r, am.msgs[0]);
        memmove(am.msgs, am.msgs + 1, (size_t)--am.nmsg * sizeof *am.msgs);
        if (!am.nmsg)
            am.msg_event->signaled = false;
        return 0;
    case 5: ipc_out_u32(r, k->cfg.docked ? 1 : 0); return 0;   /* GetOperationMode */
    case 6: ipc_out_u32(r, k->cfg.docked ? 1 : 0); return 0;   /* GetPerformanceMode */
    case 8: ipc_out_u32(r, 0); return 0;                        /* GetBootMode */
    case 9: ipc_out_u32(r, 1); return 0;                        /* GetCurrentFocusState: in focus */
    case 60:   /* GetDefaultDisplayResolution */
        ipc_out_u32(r, k->cfg.docked ? 1920 : 1280);
        ipc_out_u32(r, k->cfg.docked ? 1080 : 720);
        return 0;
    case 61: ipc_out_copy_handle(r, kernel_event_handle(k, am.misc_event)); return 0;
    case 66: return 0;                                          /* SetCpuBoostMode */
    default: (void)self; return ipc_unwritten(r);
    }
}

static uint32_t self_controller(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    /* settings the game makes about itself: accepted */
    case 0: case 1: case 2: case 3: case 4: case 10: case 11: case 12: case 13: case 14: case 15: case 16:
    case 17: case 18: case 19: case 50: case 51: case 61: case 62: case 64: case 65: case 68: case 69: case 71:
    case 100: case 110:
        return 0;
    /* GetLibraryAppletLaunchableEvent: signalled while the application may start a library applet,
       which it always may here. Prinny 1 waits on it when the player saves (2026-12-03): with the
       shared, never-signalled event the game froze on the "Saving" screen. */
    case 9: ipc_out_copy_handle(r, kernel_event_handle(r->k, am.launchable_event)); return 0;
    case 40: ipc_out_u64(r, 1); return 0;                     /* CreateManagedDisplayLayer */
    case 63: ipc_out_u32(r, 0); return 0;                     /* GetIdleTimeDetectionExtension */
    case 90: ipc_out_u64(r, 0); return 0;                     /* GetAccumulatedSuspendedTickValue */
    case 91: ipc_out_copy_handle(r, kernel_event_handle(r->k, am.misc_event)); return 0;
    default: (void)self; return ipc_unwritten(r);
    }
}

static uint32_t window_controller(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    case 1: ipc_out_u64(r, 0x51); return 0;   /* GetAppletResourceUserId */
    case 10: return 0;                        /* AcquireForegroundRights */
    default: (void)self; return ipc_unwritten(r);
    }
}

static uint32_t audio_controller(hos_object *self, ipc_req *r)
{
    float one = 1.0f;
    switch (r->cmd) {
    case 0: case 3: case 4: return 0;
    case 1: case 2: ipc_out_bytes(r, &one, 4); return 0;
    default: (void)self; return ipc_unwritten(r);
    }
}

static uint32_t display_controller(hos_object *self, ipc_req *r)
{
    (void)self;
    return ipc_unwritten(r);
}

static uint32_t debug_functions(hos_object *self, ipc_req *r)
{
    (void)self;
    return ipc_unwritten(r);
}

/* ---- library applets ----------------------------------------------------------------------------------
   The system's own programs a game starts on top of itself (error viewer, keyboard, user picker...),
   through ILibraryAppletCreator. None exists here: an applet the game starts ends at once, with a
   success result and no output, which is what the games get when the user closes it. The exception
   is an offline web page that lists choices (Prinny 1's save slots, web_choices.h): the game window
   shows them, and the applet ends with the player's choice. */

/* IStorage: a block of bytes passed to or from an applet. */
typedef struct {
    uint8_t *data;
    uint32_t size;
} am_storage;

static void storage_destroy(hos_object *o)
{
    am_storage *st = o->state;
    free(st->data);
    free(st);
}

/* IStorageAccessor: holds a reference to its IStorage (its state) and reads or writes its bytes. */
static void storage_accessor_destroy(hos_object *o)
{
    ipc_object_unref(o->state);
}

static uint32_t storage_accessor(hos_object *self, ipc_req *r)
{
    am_storage *st = ((hos_object *)self->state)->state;
    const ipc_buffer *b;
    uint64_t off;
    switch (r->cmd) {
    case 0: ipc_out_u64(r, st->size); return 0;   /* GetSize */
    case 10:                                      /* Write(s64 offset, A buffer) */
        off = ipc_in_u64(r, 0);
        b = in_buf(r);
        if (!b || off > st->size || b->size > st->size - off) return 0x1F480u;   /* out of range */
        if (b->size && mem_ok(b->addr, b->size, MEM_R)) memcpy(st->data + off, mem_ptr(b->addr), b->size);
        return 0;
    case 11:                                      /* Read(s64 offset, B buffer) */
        off = ipc_in_u64(r, 0);
        b = out_buf(r);
        if (!b || off > st->size) return 0x1F480u;
        buf_write(b, st->data + off, st->size - (uint32_t)off);
        return 0;
    default: return ipc_unwritten(r);
    }
}

static uint32_t storage_handle(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    case 0: {   /* Open: IStorageAccessor */
        hos_object *o = ipc_object_new("am::IStorageAccessor", storage_accessor, self);
        if (!o) return 0x3E802u;
        ipc_object_ref(self);
        o->destroy = storage_accessor_destroy;
        ipc_out_object(r, o);
        return 0;
    }
    default: return ipc_unwritten(r);
    }
}

static hos_object *storage_new(uint32_t size)
{
    am_storage *st = calloc(1, sizeof *st);
    hos_object *o;
    if (!st || !(st->data = calloc(1, size ? size : 1))) {
        free(st);
        return NULL;
    }
    st->size = size;
    if ((o = ipc_object_new("am::IStorage", storage_handle, st)))
        o->destroy = storage_destroy;
    else
        storage_destroy(&(hos_object){.state = st});
    return o;
}

enum { APPLET_WEB = 0x13, APPLET_OFFLINE_WEB = 0x17 };
/* WebExitReason (switchbrew): 0 the user closed the page, 3 the page went to a callback address */
enum { WEB_EXIT_CLOSED = 0, WEB_EXIT_LAST_URL = 3 };

typedef struct {
    uint32_t id, mode;
    kevent *state_event;      /* signalled when the applet ends */
    bool started, done, popped;
    web_choices *choices;     /* a page of choices the game window can show (web_choices.h), or NULL */
    uint32_t exit_reason;     /* the web applets' result */
    char last_url[64];
} am_applet;

/* The page waiting for the player's choice, one at a time. The game window shows it
   (applet_web_pending) and answers (applet_web_answer); the kernel lock guards it. */
static struct {
    am_applet *applet;
    volatile bool pending;    /* read by the window without the lock, to know when to look */
    volatile bool host_ui;    /* a window can show pages (not the deep test, not the command line) */
} web;

/* The web applets' input (switchbrew, Internet Browser): an 8-byte header (u16 count of TLVs, u16
   pad, u32 shim kind), then TLVs (u16 type, u16 size, u32 pad, data). Logs the document or URL asked
   for, so a log says which page a game wanted to show, and reads the choices on an offline page. */
static void read_web_args(am_applet *a, const am_storage *st)
{
    uint32_t n, off = 8;
    if (st->size < 8) return;
    n = st->data[0] | (uint32_t)st->data[1] << 8;
    for (uint32_t i = 0; i < n && off + 8 <= st->size; i++) {
        uint32_t type = st->data[off] | (uint32_t)st->data[off + 1] << 8;
        uint32_t size = st->data[off + 2] | (uint32_t)st->data[off + 3] << 8;
        off += 8;
        if (size > st->size - off) break;
        if ((type == 1 || type == 6) && size) {   /* the initial URL, the offline document path */
            char *text = malloc(size + 1u);
            if (!text) return;
            memcpy(text, st->data + off, size);
            text[size] = 0;
            LOGI(SUB_HOS, "library applet 0x%02X: %s %.200s", a->id, type == 1 ? "URL" : "document", text);
            if (type == 6 && a->id == APPLET_OFFLINE_WEB && !a->choices) {
                if ((a->choices = malloc(sizeof *a->choices)) && !web_choices_parse(text, a->choices)) {
                    free(a->choices);
                    a->choices = NULL;
                }
                if (a->choices) LOGI(SUB_HOS, "library applet 0x%02X: a page of %d choices", a->id, a->choices->count);
            }
            free(text);
        }
        off += size;
    }
}

/* Ends the applet (kernel lock held): choice i of its page, or -1 for closed. */
static void applet_finish(am_applet *a, int choice)
{
    if (a->done) return;
    if (a->choices && choice >= 0 && choice < a->choices->count) {
        a->exit_reason = WEB_EXIT_LAST_URL;
        web_choices_url(choice, a->last_url, sizeof a->last_url);
        LOGI(SUB_HOS, "library applet 0x%02X: choice %d (%s)", a->id, choice, a->choices->title[choice]);
    } else {
        a->exit_reason = WEB_EXIT_CLOSED;
        a->last_url[0] = 0;
        LOGI(SUB_HOS, "library applet 0x%02X: closed", a->id);
    }
    a->done = true;
    if (web.applet == a) {
        web.applet = NULL;
        web.pending = false;
    }
    kevent_signal(a->state_event);
}

static void applet_destroy(hos_object *o)
{
    am_applet *a = o->state;
    if (web.applet == a) {   /* the game let go of it unanswered */
        web.applet = NULL;
        web.pending = false;
    }
    kevent_unref(a->state_event);
    free(a->choices);
    free(a);
}

void applet_set_host_ui(bool shown)
{
    web.host_ui = shown;
}

bool applet_web_pending(kernel *k, web_choices *out)
{
    bool got = false;
    if (!web.pending) return false;
    pen_mutex_lock(&k->lock);
    if (web.applet && web.applet->choices) {
        *out = *web.applet->choices;
        got = true;
    }
    pen_mutex_unlock(&k->lock);
    return got;
}

void applet_web_answer(kernel *k, int choice)
{
    pen_mutex_lock(&k->lock);
    if (web.applet) applet_finish(web.applet, choice);
    pen_mutex_unlock(&k->lock);
}

static uint32_t applet_accessor(hos_object *self, ipc_req *r)
{
    am_applet *a = self->state;
    switch (r->cmd) {
    case 0: ipc_out_copy_handle(r, kernel_event_handle(r->k, a->state_event)); return 0;   /* GetAppletStateChangedEvent */
    case 1: ipc_out_u32(r, a->done ? 1 : 0); return 0;     /* IsCompleted */
    case 10: {                                              /* Start */
        /* development, the deep test: the choices to make, one per page in order ("0,1"), the last repeated */
        static int pages;
        const char *pick = getenv("PEN_WEB_PICK");
        a->started = true;
        if (pick && a->choices) {
            for (int i = 0; i < pages && strchr(pick, ','); i++) pick = strchr(pick, ',') + 1;
            pages++;
        }
        if (a->choices && web.host_ui && !web.applet) {   /* the game waits until the player chooses */
            LOGI(SUB_HOS, "library applet 0x%02X (mode %u) started: its page is shown in the game window", a->id, a->mode);
            web.applet = a;
            web.pending = true;
            return 0;
        }
        LOGI(SUB_HOS, "library applet 0x%02X (mode %u) started: it ends at once, as if %s", a->id, a->mode,
             a->choices && pick && atoi(pick) >= 0 ? "the player chose" : "closed by the user");
        applet_finish(a, a->choices && pick ? atoi(pick) : -1);
        return 0;
    }
    case 20: case 25: applet_finish(a, -1); return 0;       /* RequestExit, Terminate */
    case 30: return 0;                                      /* GetResult: success */
    case 100: {                                             /* PushInData(IStorage) */
        if (r->nin_objects && r->in_objects[0] && r->in_objects[0]->state) {
            const am_storage *st = r->in_objects[0]->state;
            LOGD(SUB_HOS, "library applet 0x%02X: %u bytes in", a->id, st->size);
            if (a->id == APPLET_WEB || a->id == APPLET_OFFLINE_WEB)
                read_web_args(a, st);
        }
        return 0;
    }
    case 101: {                                             /* PopOutData */
        hos_object *o;
        am_storage *st;
        uint64_t n = strlen(a->last_url);
        /* the web applets return a WebCommonReturnValue (0x1010 bytes): u32 exit reason, pad, the
           last URL (0x1000) and its length (u64). Prinny 1 wants exactly 0x1010 bytes. */
        if ((a->id != APPLET_WEB && a->id != APPLET_OFFLINE_WEB) || !a->done || a->popped)
            return AM_NO_MESSAGE;
        if (!(o = storage_new(0x1010))) return 0x3E802u;
        st = o->state;
        memcpy(st->data, &a->exit_reason, 4);
        memcpy(st->data + 8, a->last_url, n);
        memcpy(st->data + 0x1008, &n, 8);
        a->popped = true;
        ipc_out_object(r, o);
        return 0;
    }
    case 120: ipc_out_u32(r, a->id); ipc_out_u32(r, a->mode); return 0;   /* GetLibraryAppletInfo */
    default: return ipc_unwritten(r);
    }
}

static uint32_t applet_creator(hos_object *self, ipc_req *r)
{
    (void)self;
    switch (r->cmd) {
    case 0: {   /* CreateLibraryApplet(u32 applet id, u32 mode) */
        am_applet *a = calloc(1, sizeof *a);
        hos_object *o;
        if (!a || !(a->state_event = kevent_new("am library applet state"))) {
            free(a);
            return 0x3E802u;
        }
        a->id = ipc_in_u32(r, 0);
        a->mode = ipc_in_u32(r, 4);
        if (!(o = ipc_object_new("am::ILibraryAppletAccessor", applet_accessor, a))) {
            applet_destroy(&(hos_object){.state = a});
            return 0x3E802u;
        }
        o->destroy = applet_destroy;
        ipc_out_object(r, o);
        return 0;
    }
    case 10: {   /* CreateStorage(s64 size) */
        uint64_t size = ipc_in_u64(r, 0);
        hos_object *o;
        if (size > 0x1000000u || !(o = storage_new((uint32_t)size))) return 0x3E802u;
        ipc_out_object(r, o);
        return 0;
    }
    default: return ipc_unwritten(r);
    }
}

static uint32_t application_functions(hos_object *self, ipc_req *r)
{
    kernel *k = r->k;
    switch (r->cmd) {
    case 1: return AM_NO_DATA_IN_CHANNEL;                     /* PopLaunchParameter: none */
    case 20: ipc_out_u64(r, 0); return 0;                     /* EnsureSaveData: nothing to create on the console */
    case 21: ipc_out_u64(r, language_code(k->cfg.language)); return 0;   /* GetDesiredLanguage */
    case 22: return 0;                                        /* SetTerminateResult */
    case 40: ipc_out_u32(r, 1); return 0;                     /* NotifyRunning */
    case 50: {                                                /* GetPseudoDeviceId */
        uint8_t id[16] = {0x50, 0x65, 0x6E, 0x67, 0x75, 0x69, 0x6E};
        ipc_out_bytes(r, id, 16);
        return 0;
    }
    case 66: case 67: case 68: case 100: case 101: return 0;  /* game play recording, screenshots */
    case 130: ipc_out_copy_handle(r, kernel_event_handle(k, am.misc_event)); return 0;   /* GetGpuErrorDetectedSystemEvent */
    default: (void)self; return ipc_unwritten(r);
    }
}

static uint32_t application_proxy(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    case 0: out_iface(r, "am::ICommonStateGetter", common_state_getter); return 0;
    case 1: out_iface(r, "am::ISelfController", self_controller); return 0;
    case 2: out_iface(r, "am::IWindowController", window_controller); return 0;
    case 3: out_iface(r, "am::IAudioController", audio_controller); return 0;
    case 4: out_iface(r, "am::IDisplayController", display_controller); return 0;
    case 11: out_iface(r, "am::ILibraryAppletCreator", applet_creator); return 0;
    case 20: out_iface(r, "am::IApplicationFunctions", application_functions); return 0;
    case 1000: out_iface(r, "am::IDebugFunctions", debug_functions); return 0;
    default: (void)self; return ipc_unwritten(r);
    }
}

static uint32_t applet_oe(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    case 0: out_iface(r, "am::IApplicationProxy", application_proxy); return 0;   /* OpenApplicationProxy */
    default: (void)self; return ipc_unwritten(r);
    }
}

hos_object *service_applet_oe(struct kernel *k, const char *name)
{
    (void)k;
    (void)name;
    if (!am.msg_event) {
        am.msg_event = kevent_new("am message");
        am.misc_event = kevent_new("am misc");
        am.launchable_event = kevent_new("am library applet launchable");
        kevent_signal(am.launchable_event);
        push_message(MSG_FOCUS_STATE_CHANGED);
    }
    return ipc_object_new("appletOE", applet_oe, NULL);
}
