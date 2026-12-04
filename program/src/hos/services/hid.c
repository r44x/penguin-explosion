/* hid: controllers. The game sets up which controller styles it supports and reads their
   state from a shared memory block. Player 1 is a Pro Controller fed from the host (hid_input). */
#include "hos/hid_input.h"

#include "core/log.h"
#include "core/thread.h"
#include "hos/services/common.h"

#define HID_SHMEM_SIZE 0x40000

static kshmem *shmem;
static kevent *style_event;
static uint32_t supported_styles;
static uint64_t hold_type;

/* Shared memory layout (public, firmware 9): npad entries at 0x9A00, 0x5000 bytes per player. */
#define NPAD_BASE 0x9A00
#define NPAD_SIZE 0x5000
#define LIFO_ENTRIES 17
#define COMMON_LIFO_SIZE (0x20 + LIFO_ENTRIES * 0x30)
#define FULL_KEY_LIFO 0x28
#define DEVICE_TYPE 0x4128
#define SYSTEM_PROPERTIES 0x4130
#define BATTERY_LEVEL 0x413C

static uint64_t sampling;

/* Appends one Full Key state (buttons, sticks, attributes) to player 1's ring buffer. */
static void npad_push(uint8_t *npad, uint64_t buttons, int32_t lx, int32_t ly, int32_t rx, int32_t ry)
{
    uint8_t *lifo = npad + FULL_KEY_LIFO, *entry;
    uint64_t tail = rd64(lifo + 0x10), count = rd64(lifo + 0x18);
    uint32_t attributes = 1 | 2;   /* connected, wired */
    tail = (tail + 1) % LIFO_ENTRIES;
    entry = lifo + 0x20 + tail * 0x30;
    sampling++;
    memcpy(entry, &sampling, 8);            /* storage sampling number */
    memcpy(entry + 8, &sampling, 8);        /* state sampling number */
    memcpy(entry + 0x10, &buttons, 8);
    memcpy(entry + 0x18, &lx, 4);
    memcpy(entry + 0x1C, &ly, 4);
    memcpy(entry + 0x20, &rx, 4);
    memcpy(entry + 0x24, &ry, 4);
    memcpy(entry + 0x28, &attributes, 4);
    memcpy(lifo + 0x08, &(uint64_t){LIFO_ENTRIES}, 8);
    memcpy(lifo + 0x10, &tail, 8);
    count = count < LIFO_ENTRIES ? count + 1 : LIFO_ENTRIES;
    memcpy(lifo + 0x18, &count, 8);
}

/* Player 1: a Pro Controller, connected. */
static void npad_connect_player1(void)
{
    uint8_t *npad = shmem->data + NPAD_BASE;
    uint32_t style = 1, device = 1, color_attr = 0, main_color = 0xFF2D2D2D, sub_color = 0xFFE6E6E6, battery = 4;
    uint64_t props = (1u << 9) | (1u << 10);   /* plus and minus buttons available */
    memset(npad, 0, NPAD_SIZE);
    memcpy(npad + 0x0, &style, 4);           /* style set: Full Key (Pro Controller) */
    memcpy(npad + 0x4, &(uint32_t){0}, 4);   /* joy assignment: dual */
    memcpy(npad + 0x8, &color_attr, 4);
    memcpy(npad + 0xC, &main_color, 4);
    memcpy(npad + 0x10, &sub_color, 4);
    memcpy(npad + DEVICE_TYPE, &device, 4);
    memcpy(npad + SYSTEM_PROPERTIES, &props, 8);
    for (int i = 0; i < 3; i++)
        memcpy(npad + BATTERY_LEVEL + i * 4, &battery, 4);
    npad_push(npad, 0, 0, 0, 0, 0);
}

/* The stick-direction bits the console sets past about half of a stick's range. */
static uint64_t stick_bits(int32_t x, int32_t y, uint64_t left, uint64_t up, uint64_t right, uint64_t down)
{
    const int32_t t = 16384;
    return (x < -t ? left : 0) | (x > t ? right : 0) | (y > t ? up : 0) | (y < -t ? down : 0);
}

static hid_script_fn script;

void hid_set_script(hid_script_fn fn) { script = fn; }

void hid_frame_presented(unsigned frame)
{
    if (script && shmem) {   /* a stick-direction bit in the script pushes that stick all the way */
        const int32_t m = 32767;
        uint64_t b = script(frame);
        int32_t lx = (b & PAD_LSTICK_RIGHT ? m : 0) - (b & PAD_LSTICK_LEFT ? m : 0);
        int32_t ly = (b & PAD_LSTICK_UP ? m : 0) - (b & PAD_LSTICK_DOWN ? m : 0);
        int32_t rx = (b & PAD_RSTICK_RIGHT ? m : 0) - (b & PAD_RSTICK_LEFT ? m : 0);
        int32_t ry = (b & PAD_RSTICK_UP ? m : 0) - (b & PAD_RSTICK_DOWN ? m : 0);
        npad_push(shmem->data + NPAD_BASE, b & 0xFFFFFFu, lx, ly, rx, ry);
    }
}

void hid_input(const pad_state *p)
{
    static uint64_t last;
    uint64_t now = pen_now_ns(), buttons;
    if (script || !shmem || now - last < 4000000u) return;
    last = now;
    buttons = p->buttons & 0xFFFFu;
    buttons |= stick_bits(p->lx, p->ly, PAD_LSTICK_LEFT, PAD_LSTICK_UP, PAD_LSTICK_RIGHT, PAD_LSTICK_DOWN);
    buttons |= stick_bits(p->rx, p->ry, PAD_RSTICK_LEFT, PAD_RSTICK_UP, PAD_RSTICK_RIGHT, PAD_RSTICK_DOWN);
    npad_push(shmem->data + NPAD_BASE, buttons, p->lx, p->ly, p->rx, p->ry);
}

static uint32_t applet_resource(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    case 0: ipc_out_copy_handle(r, kernel_shmem_handle(r->k, shmem)); return 0;   /* GetSharedMemoryHandle */
    default: (void)self; return ipc_unwritten(r);
    }
}

static uint32_t vibration_list(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    case 0: return 0;   /* ActivateVibrationDevice */
    default: (void)self; return ipc_unwritten(r);
    }
}

static uint32_t hid_handle(hos_object *self, ipc_req *r)
{
    switch (r->cmd) {
    case 0: out_iface(r, "hid::IAppletResource", applet_resource); return 0;   /* CreateAppletResource */
    /* activation and settings the game makes: accepted */
    case 1: case 11: case 21: case 31: case 32: case 51: case 66: case 67: case 69: case 70: case 72: case 79:
    case 104: case 107: case 122: case 123: case 124: case 125: case 126: case 127: case 128:
    case 130: case 132: case 133: case 201: case 204: case 206: case 300: case 1000:
        return 0;
    case 68: ipc_out_u32(r, 1); return 0;                                   /* IsSixAxisSensorFusionEnabled */
    case 80: ipc_out_u32(r, 1); return 0;                                   /* GetGyroscopeZeroDriftMode */
    case 82: ipc_out_u32(r, 1); return 0;                                   /* IsSixAxisSensorAtRest */
    case 100: supported_styles = ipc_in_u32(r, 0); return 0;                /* SetSupportedNpadStyleSet */
    case 101: ipc_out_u32(r, supported_styles); return 0;                   /* GetSupportedNpadStyleSet */
    case 102: return 0;                                                     /* SetSupportedNpadIdType */
    case 103: case 109:                                                     /* ActivateNpad(WithRevision) */
        kevent_signal(style_event);
        return 0;
    case 106: ipc_out_copy_handle(r, kernel_event_handle(r->k, style_event)); return 0;   /* AcquireNpadStyleSetUpdateEventHandle */
    case 108: ipc_out_u64(r, 1); return 0;                                  /* GetPlayerLedPattern */
    case 120: hold_type = ipc_in_u64(r, 8); return 0;                       /* SetNpadJoyHoldType(aruid, type) */
    case 121: ipc_out_u64(r, hold_type); return 0;                          /* GetNpadJoyHoldType */
    case 129: ipc_out_u64(r, 0); return 0;                                  /* GetNpadHandheldActivationMode */
    case 131: ipc_out_u32(r, 0); return 0;                                  /* IsUnintendedHomeButtonInputProtectionEnabled */
    case 200: ipc_out_u32(r, 1); ipc_out_u32(r, 1); return 0;               /* GetVibrationDeviceInfo: linear resonant, left */
    case 202: { uint8_t v[16] = {0}; ipc_out_bytes(r, v, 16); return 0; }   /* GetActualVibrationValue */
    case 203: out_iface(r, "hid::IActiveVibrationDeviceList", vibration_list); return 0;
    case 205: ipc_out_u32(r, 1); return 0;                                  /* IsVibrationPermitted */
    case 1001: ipc_out_u64(r, 0); return 0;                                 /* GetNpadCommunicationMode */
    default: (void)self; return ipc_unwritten(r);
    }
}

hos_object *service_hid(struct kernel *k, const char *name)
{
    (void)k;
    (void)name;
    if (!shmem) {
        shmem = kshmem_new("hid", HID_SHMEM_SIZE);
        style_event = kevent_new("hid style set update");
        if (!shmem || !style_event)
            return NULL;
        npad_connect_player1();
    }
    return ipc_object_new("hid", hid_handle, NULL);
}
