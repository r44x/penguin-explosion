/* audren:u: the audio renderer. The game sends its voices, mixes and sinks every audio frame
   (RequestUpdate) and waits on an event the renderer signals once per frame. A host clock thread
   mixes one frame (sample_count samples) each period and hands it to the audio output, if any.

   Mixed so far: PCM16 voices (any channel count), resampled linearly to the output rate, through
   their channel resources' volumes into the mix buffers; the final mix volume; the device sink's
   two inputs as left and right. Not yet: ADPCM and other formats, biquad filters, effects,
   sub-mixes and splitters (each logged once when a game uses it). */
#include "hos/audio_output.h"

#include "core/log.h"
#include "core/thread.h"
#include "hos/services/common.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define REV_MAGIC 0x30564552u   /* "REV0" */

/* sizes of one entry in the update data (input / output) */
#define MEMPOOL_IN 0x20
#define MEMPOOL_OUT 0x10
#define VOICE_IN 0x170
#define VOICE_OUT 0x10
#define EFFECT_IN 0xC0
#define EFFECT_OUT 0x10
#define SINK_IN 0x140
#define SINK_OUT 0x20
#define PERF_OUT 0x10
#define BEHAVIOR_OUT 0xB0
#define RENDER_INFO_OUT 0x10

#define VRES_IN 0x70
#define MIX_IN 0x930
#define MAX_MIX_BUFFERS 24

enum { POOL_REQUEST_DETACH = 2, POOL_DETACHED = 3, POOL_REQUEST_ATTACH = 4, POOL_ATTACHED = 5 };

/* VoiceInfo (input, 0x170 bytes), as the dumps show it (REV8):
   +0x00 u32 id, +0x08 u8 is_new, +0x09 u8 is_used, +0x0A u8 play state (0 started, 1 stopped,
   2 paused), +0x0B u8 sample format (2 PCM16, 6 ADPCM), +0x0C u32 sample rate, +0x18 u32 channel
   count, +0x1C f32 pitch, +0x20 f32 volume, +0x24 two biquad filters, +0x3C u32 wave buffer count,
   +0x40 s16 wave buffer head, +0x58 u32 destination mix id, +0x5C u32 destination splitter id,
   +0x60 four wave buffers of 0x38 bytes, +0x140 u32 channel resource ids[6].
   Wave buffer: +0x00 u64 address, +0x08 u64 size, +0x10 s32 start sample, +0x14 s32 end sample,
   +0x18 u8 looping, +0x19 u8 end of stream, +0x1A u8 sent to the renderer before (0 = newly appended).
   Voice channel resource (0x70): u32 id, f32 volume into each of 24 mix buffers, u8 is_used. */
enum { VOICE_STARTED = 0, VOICE_STOPPED = 1, VOICE_PAUSED = 2 };
enum { FMT_PCM16 = 2 };

typedef struct {
    uint8_t in[VOICE_IN];      /* the latest parameters */
    bool queued[4];            /* wave buffers the game appended and the renderer hasn't finished */
    uint32_t cur, offset;      /* playing wave buffer slot, and samples into it */
    double frac;               /* position between the previous sample and the current one */
    float prev[6];             /* the previous sample of each channel (linear interpolation) */
    uint64_t played;           /* samples played since the voice started */
    uint32_t consumed;         /* wave buffers finished */
    uint8_t last_state;
    bool ended;                /* the last wave buffer finished was marked end of stream */
} voice_state;

typedef struct {
    kernel *k;
    uint32_t sample_rate, sample_count, mix_buffers, voices, sinks, effects, revision;
    kevent *event;
    bool started;
    volatile bool quit;
    pen_thread timer;
    bool timer_running;
    int vtimer;                /* deterministic mode: the kernel's virtual timer, -1 if none */
    voice_state *vs;           /* by voice id */
    float (*res)[MAX_MIX_BUFFERS];   /* channel resource volumes, by id */
    uint32_t nres;
    float final_volume;
    uint8_t sink_inputs[2];
    float *mix;                /* mix_buffers x sample_count */
    int16_t *pcm;              /* the frame for the output, interleaved stereo */
    bool warned_format, warned_submix, warned_effect;
    /* health, logged every 10 s when something went wrong (audio_health): frames the clock was late
       for and dropped, its longest wait for the kernel lock, voice frames cut short for lack of data */
    uint32_t late_frames, caught_up, starved, frames_seen;   /* the sound health log, every 10 s */
    uint64_t lock_wait_max;
} renderer;

static audio_output_fn output_fn;
static volatile bool output_held;

void audio_output_hold(bool held) { output_held = held; }
static void *output_user;

void audio_output_set(audio_output_fn fn, void *user)
{
    output_fn = fn;
    output_user = user;
}

void audio_output_push(const int16_t *stereo, uint32_t frames, uint32_t rate)
{
    if (output_fn) output_fn(stereo, frames, rate, output_user);
}

static uint32_t voice_rate(const voice_state *v) { return rd32(v->in + 0x0C); }

/* One sample of channel ch at the voice's position; false when no wave buffer is ready. Moves to
   the next wave buffer at the end of one, counting it as consumed. */
static bool voice_sample(voice_state *v, uint32_t ch, uint32_t nch, float *out)
{
    for (int guard = 0; guard < 5; guard++) {
        const uint8_t *wb = v->in + 0x60 + v->cur * 0x38;
        uint32_t addr = rd32(wb), start = rd32(wb + 0x10), end = rd32(wb + 0x14), at;
        if (!v->queued[v->cur]) return false;
        at = start + v->offset;
        if (at < end) {
            uint32_t a = addr + (at * nch + ch) * 2;
            int16_t x = 0;
            if (mem_ok(a, 2, MEM_R)) memcpy(&x, mem_ptr(a), 2);
            *out = (float)x;
            return true;
        }
        v->offset = 0;
        if (wb[0x18]) continue;   /* looping: plays again until the game replaces it */
        v->ended = wb[0x19] != 0;
        v->queued[v->cur] = false;
        v->consumed++;
        v->cur = (v->cur + 1) & 3;
    }
    return false;
}

/* Adds one frame of a voice into the mix buffers. */
static void mix_voice(renderer *rd, voice_state *v)
{
    uint32_t nch = rd32(v->in + 0x18), n = rd->sample_count;
    float pitch, volume;
    double step;
    if (nch < 1 || nch > 6) return;
    if (v->in[0x0B] != FMT_PCM16) {
        if (!rd->warned_format) LOGW(SUB_AUDIO, "voice sample format %u isn't mixed yet (only PCM16)", v->in[0x0B]);
        rd->warned_format = true;
        return;
    }
    if (rd32(v->in + 0x58) != 0 && !rd->warned_submix) {
        LOGW(SUB_AUDIO, "voice into mix %u: sub-mixes aren't written yet, mixed into the final mix", rd32(v->in + 0x58));
        rd->warned_submix = true;
    }
    memcpy(&pitch, v->in + 0x1C, 4);
    memcpy(&volume, v->in + 0x20, 4);
    if (!(pitch > 0.0f) || pitch > 16.0f) pitch = 1.0f;
    step = (double)pitch * voice_rate(v) / rd->sample_rate;
    for (uint32_t i = 0; i < n; i++) {
        float s[6];
        bool have = true;
        for (uint32_t c = 0; c < nch; c++) {
            float cur;
            if (!voice_sample(v, c, nch, &cur)) { have = false; break; }
            s[c] = v->prev[c] + (cur - v->prev[c]) * (float)v->frac;
        }
        if (!have) {   /* starved: the rest of this frame is silent */
            if (v->played && !v->ended) rd->starved++;   /* mid-sound: the game didn't refill it in time */
            break;
        }
        for (uint32_t c = 0; c < nch; c++) {
            uint32_t id = rd32(v->in + 0x140 + c * 4);
            if (id >= rd->nres) continue;
            for (uint32_t b = 0; b < rd->mix_buffers && b < MAX_MIX_BUFFERS; b++)
                rd->mix[b * n + i] += s[c] * volume * rd->res[id][b];
        }
        v->frac += step;
        while (v->frac >= 1.0) {
            for (uint32_t c = 0; c < nch; c++) {
                float cur;
                if (voice_sample(v, c, nch, &cur)) v->prev[c] = cur;
            }
            v->offset++;
            v->played++;
            v->frac -= 1.0;
        }
    }
}

/* Mixes one frame into rd->pcm. The kernel lock is held (the game changes voices under it). */
static void mix_frame(renderer *rd)
{
    uint32_t n = rd->sample_count;
    memset(rd->mix, 0, (size_t)rd->mix_buffers * n * sizeof *rd->mix);
    for (uint32_t v = 0; v < rd->voices; v++) {
        voice_state *vs = &rd->vs[v];
        if (vs->in[0x09] && vs->in[0x0A] == VOICE_STARTED) mix_voice(rd, vs);
    }
    for (uint32_t i = 0; i < n; i++) {
        for (int c = 0; c < 2; c++) {
            uint32_t b = rd->sink_inputs[c] < rd->mix_buffers ? rd->sink_inputs[c] : 0;
            float x = rd->mix[b * n + i] * rd->final_volume;
            rd->pcm[i * 2 + c] = (int16_t)(x > 32767.0f ? 32767 : x < -32768.0f ? -32768 : (int)lrintf(x));
        }
    }
}

/* Every 10 s of frames, says in the log if sound was late or cut short (a user's report of crackling
   sound then shows whether the clock waited or the game didn't feed its voices). */
static void audio_health(renderer *rd, uint64_t period)
{
    if (++rd->frames_seen * period < 10000000000ull) return;
    if (rd->late_frames || rd->starved || rd->caught_up)
        LOGI(SUB_AUDIO, "sound over the last 10 s: %u frames mixed late, %u dropped, longest wait for the kernel %.1f ms, "
             "%u voice frames cut short", rd->caught_up, rd->late_frames, rd->lock_wait_max / 1e6, rd->starved);
    rd->frames_seen = rd->late_frames = rd->caught_up = rd->starved = 0;
    rd->lock_wait_max = 0;
}

/* Late frames are mixed now, up to this many (100 ms); only a longer stall drops time. */
#define CATCH_UP 20

/* Signals the frame event every sample_count / sample_rate seconds while the game runs.
   The frame takes the kernel lock, which the game's render thread holds while the main thread
   replays and shows its frame (up to 10-20 ms with in-between frames at 21:9 or 32:9). A frame
   that missed its time is mixed as soon as the lock is free, not skipped: skipped frames left
   holes in the sound, heard as crackling. The output's cushion (platform/sound.c) covers the wait. */
static void frame_clock(void *p)
{
    renderer *rd = p;
    uint64_t period = (uint64_t)rd->sample_count * 1000000000u / (rd->sample_rate ? rd->sample_rate : 48000);
    uint64_t next = pen_now_ns() + period;
    if (getenv("PEN_PROFILE_SVC")) LOGI(SUB_AUDIO, "the sound clock runs on host thread %llu", (unsigned long long)pen_thread_os_id());
    while (!rd->quit && rd->k->state == KS_RUNNING) {
        uint64_t now = pen_now_ns(), due;
        if (now < next || output_held) {
            if (output_held) next = now + period;   /* the game is held: its sound waits with it */
            pen_sleep_ns(next - now > 1000000 ? 1000000 : next - now);
            continue;
        }
        due = (now - next) / period + 1;   /* frame times passed */
        if (due > CATCH_UP) {   /* a long stall: don't burst */
            rd->late_frames += (uint32_t)(due - CATCH_UP);
            due = CATCH_UP;
            next = now + period;
        } else {
            next += due * period;
        }
        rd->caught_up += (uint32_t)(due - 1);
        /* one frame at a time, the lock let go between them: the game's audio thread answers
           each frame's event (RequestUpdate) before the next is mixed */
        for (uint64_t f = 0; f < due && !rd->quit; f++) {
            uint64_t t0 = pen_now_ns(), w;
            pen_mutex_lock(&rd->k->lock);
            w = pen_now_ns() - t0;
            if (w > rd->lock_wait_max) rd->lock_wait_max = w;
            if (rd->started) {
                mix_frame(rd);
                kevent_signal(rd->event);
            }
            pen_mutex_unlock(&rd->k->lock);
            if (rd->started) {
                audio_output_push(rd->pcm, rd->sample_count, rd->sample_rate);
                audio_health(rd, period);
            }
            if (f + 1 < due) pen_yield();
        }
    }
}

/* Deterministic mode: the same frame from the kernel's virtual clock (kernel lock held). */
static void virtual_frame(void *p)
{
    renderer *rd = p;
    if (!rd->started) return;
    mix_frame(rd);
    kevent_signal(rd->event);
    audio_output_push(rd->pcm, rd->sample_count, rd->sample_rate);
}

static void renderer_destroy(hos_object *o)
{
    renderer *rd = o->state;
    rd->quit = true;
    if (rd->vtimer >= 0) kernel_timer_stop(rd->k, rd->vtimer);
    /* the lock is held by the caller (IPC); the clock thread may be waiting for it */
    if (rd->timer_running) {
        pen_mutex_unlock(&rd->k->lock);
        pen_thread_join(rd->timer);
        pen_mutex_lock(&rd->k->lock);
    }
    kevent_unref(rd->event);
    free(rd->vs);
    free(rd->res);
    free(rd->mix);
    free(rd->pcm);
    free(rd);
}

/* Takes one voice's new parameters: newly appended wave buffers, a restart, a stop. */
static void voice_update(renderer *rd, const uint8_t *in)
{
    uint32_t id = rd32(in);
    voice_state *v;
    if (id >= rd->voices) return;
    v = &rd->vs[id];
    if (in[0x08]) {   /* is_new: a fresh voice */
        memset(v, 0, sizeof *v);
        v->cur = (uint32_t)(int16_t)(rd32(in + 0x40) & 0xFFFF) & 3;
    }
    memcpy(v->in, in, VOICE_IN);
    for (uint32_t s = 0; s < 4; s++)
        if (!in[0x60 + s * 0x38 + 0x1A] && rd32(in + 0x60 + s * 0x38 + 0x14) > rd32(in + 0x60 + s * 0x38 + 0x10))
            v->queued[s] = true, v->ended = false;
    if (in[0x0A] == VOICE_STOPPED && v->last_state != VOICE_STOPPED) {
        /* a stopped voice gives its wave buffers back */
        for (uint32_t s = 0; s < 4; s++)
            if (v->queued[(v->cur + s) & 3]) { v->queued[(v->cur + s) & 3] = false; v->consumed++; }
        v->cur = (v->cur + 4) & 3;
        v->offset = 0;
        v->frac = 0;
        v->played = 0;
        memset(v->prev, 0, sizeof v->prev);
    }
    v->last_state = in[0x0A];
}

static uint32_t request_update(renderer *rd, ipc_req *r)
{
    const ipc_buffer *in = in_buf(r), *out = r->nb ? &r->b[0] : r->nc ? &r->c[0] : NULL;
    const uint8_t *h;
    uint8_t *o;
    uint32_t behavior, pools, voices, effects, sinks, pos, total;
    if (!in || !out || in->size < 0x40 || !mem_ok(in->addr, in->size, MEM_R) || !mem_ok(out->addr, out->size, MEM_W))
        return 0x6A899u;   /* audio: invalid update data */
    h = mem_ptr(in->addr);
    behavior = rd32(h + 4);
    pools = rd32(h + 8) / MEMPOOL_IN;
    voices = rd32(h + 0xC) / VOICE_IN;
    effects = rd32(h + 0x14) / EFFECT_IN;
    sinks = rd32(h + 0x1C) / SINK_IN;
    total = 0x40 + pools * MEMPOOL_OUT + voices * VOICE_OUT + effects * EFFECT_OUT + sinks * SINK_OUT + PERF_OUT +
            BEHAVIOR_OUT + RENDER_INFO_OUT;
    if (total > out->size) {
        LOGW(SUB_AUDIO, "audio update: output buffer 0x%X too small for 0x%X", out->size, total);
        return 0x6A899u;
    }
    o = mem_ptr(out->addr);
    memset(o, 0, total);
    {
        uint32_t hdr[16] = {rd->revision, BEHAVIOR_OUT, pools * MEMPOOL_OUT, voices * VOICE_OUT, 0, effects * EFFECT_OUT,
                            0, sinks * SINK_OUT, PERF_OUT, 0, RENDER_INFO_OUT, 0, 0, 0, 0, total};
        memcpy(o, hdr, sizeof hdr);
    }
    /* memory pools: requests to attach or detach succeed */
    pos = 0x40;
    for (uint32_t i = 0; i < pools; i++) {
        uint32_t off = 0x40 + behavior + i * MEMPOOL_IN, state = 0;
        if (off + MEMPOOL_IN <= in->size)
            state = rd32(h + off + 0x10);
        if (state == POOL_REQUEST_ATTACH) state = POOL_ATTACHED;
        else if (state == POOL_REQUEST_DETACH) state = POOL_DETACHED;
        memcpy(o + pos + i * MEMPOOL_OUT, &state, 4);
    }
    /* voice channel resources: the volumes from each voice channel into the mix buffers */
    pos = 0x40 + behavior + pools * MEMPOOL_IN;
    {
        uint32_t nres = rd32(h + 0x10) / VRES_IN;
        for (uint32_t i = 0; i < nres && pos + (i + 1) * VRES_IN <= in->size; i++) {
            const uint8_t *e = h + pos + i * VRES_IN;
            uint32_t id = rd32(e);
            if (id < rd->nres && e[0x64]) memcpy(rd->res[id], e + 4, sizeof rd->res[id]);
        }
        pos += rd32(h + 0x10);
    }
    /* voices; their output: u64 samples played, u32 wave buffers consumed, u32 drops */
    for (uint32_t i = 0; i < voices && pos + (i + 1) * VOICE_IN <= in->size; i++) {
        const uint8_t *e = h + pos + i * VOICE_IN;
        uint32_t id = rd32(e);
        uint8_t *vo = o + 0x40 + pools * MEMPOOL_OUT + i * VOICE_OUT;
        voice_update(rd, e);
        if (id < rd->voices) {
            memcpy(vo, &rd->vs[id].played, 8);
            memcpy(vo + 8, &rd->vs[id].consumed, 4);
        }
    }
    pos += voices * VOICE_IN;
    if (effects && !rd->warned_effect) {
        LOGW(SUB_AUDIO, "%u effects: effects aren't written yet (skipped)", effects);
        rd->warned_effect = true;
    }
    pos += rd32(h + 0x14);
    {   /* mixes: the final mix (id 0) volume. From REV7 the section may start with a 0x20-byte header
           and hold only the mixes that changed. */
        uint32_t size = rd32(h + 0x18), first = size % MIX_IN == 0x20 ? 0x20 : 0;
        for (uint32_t m = first; m + MIX_IN <= size && pos + m + MIX_IN <= in->size; m += MIX_IN) {
            const uint8_t *e = h + pos + m;
            if (e[0x0C] && rd32(e + 0x10) == 0) memcpy(&rd->final_volume, e, 4);
            else if (e[0x0C] && !rd->warned_submix) {
                LOGW(SUB_AUDIO, "sub-mix %u isn't written yet", rd32(e + 0x10));
                rd->warned_submix = true;
            }
        }
        pos += size;
    }
    /* sinks: the device sink's first two inputs are the left and right mix buffers */
    for (uint32_t i = 0; i < sinks && pos + (i + 1) * SINK_IN <= in->size; i++) {
        const uint8_t *e = h + pos + i * SINK_IN;
        if (e[0] == 1 && e[1] && rd32(e + 0x120) >= 1) {
            rd->sink_inputs[0] = e[0x124];
            rd->sink_inputs[1] = rd32(e + 0x120) >= 2 ? e[0x125] : e[0x124];
        }
    }
    return 0;
}

static uint32_t renderer_handle(hos_object *self, ipc_req *r)
{
    renderer *rd = self->state;
    switch (r->cmd) {
    case 0: ipc_out_u32(r, rd->sample_rate); return 0;
    case 1: ipc_out_u32(r, rd->sample_count); return 0;
    case 2: ipc_out_u32(r, rd->mix_buffers); return 0;
    case 3: ipc_out_u32(r, rd->started ? 0 : 1); return 0;   /* GetState: 0 started, 1 stopped */
    case 4: case 10: return request_update(rd, r);           /* RequestUpdate(Auto) */
    case 5:                                                  /* Start */
        rd->started = true;
        if (kernel_is_deterministic()) {
            if (rd->vtimer < 0)
                rd->vtimer = kernel_timer_start(r->k, (uint64_t)rd->sample_count * 1000000000u / (rd->sample_rate ? rd->sample_rate : 48000),
                                                virtual_frame, rd);
        } else if (!rd->timer_running)
            rd->timer_running = pen_thread_start(&rd->timer, frame_clock, rd, "audio clock");
        return 0;
    case 6: rd->started = false; return 0;                   /* Stop */
    case 7: ipc_out_copy_handle(r, kernel_event_handle(r->k, rd->event)); return 0;   /* QuerySystemEvent */
    case 8: return 0;                                        /* SetRenderingTimeLimit */
    case 9: ipc_out_u32(r, 100); return 0;                   /* GetRenderingTimeLimit */
    default: return ipc_unwritten(r);
    }
}

/* ---- IAudioDevice ---- */

static const char device_name[] = "AudioTvOutput";

static uint32_t device_handle(hos_object *self, ipc_req *r)
{
    static kevent *dev_event;
    float vol = 1.0f;
    (void)self;
    if (!dev_event) dev_event = kevent_new("audio device");
    switch (r->cmd) {
    case 0: case 6: {   /* ListAudioDeviceName(Auto) */
        const ipc_buffer *b = out_buf(r);
        char name[0x100] = {0};
        memcpy(name, device_name, sizeof device_name);
        ipc_out_u32(r, b && buf_write(b, name, sizeof name) ? 1 : 0);
        return 0;
    }
    case 1: case 7: return 0;                         /* SetAudioDeviceOutputVolume */
    case 2: case 8: ipc_out_bytes(r, &vol, 4); return 0;
    case 3: case 10: case 13: {                       /* GetActiveAudioDeviceName */
        const ipc_buffer *b = out_buf(r);
        char name[0x100] = {0};
        memcpy(name, device_name, sizeof device_name);
        if (b) buf_write(b, name, sizeof name);
        return 0;
    }
    case 4: case 11: case 12:                         /* Query...Event */
        ipc_out_copy_handle(r, kernel_event_handle(r->k, dev_event));
        return 0;
    case 5: ipc_out_u32(r, 2); return 0;              /* GetActiveChannelCount */
    default: return ipc_unwritten(r);
    }
}

/* ---- the manager ---- */

static uint32_t audren_handle(hos_object *self, ipc_req *r)
{
    (void)self;
    switch (r->cmd) {
    case 0: {   /* OpenAudioRenderer(AudioRendererParameter, u64 work size, u64 aruid; transfer memory, process) */
        renderer *rd = calloc(1, sizeof *rd);
        hos_object *o;
        if (!rd || r->in_size < 0x34) { free(rd); return 0x6A899u; }
        rd->k = r->k;
        rd->vtimer = -1;
        rd->sample_rate = ipc_in_u32(r, 0);
        rd->sample_count = ipc_in_u32(r, 4);
        rd->mix_buffers = ipc_in_u32(r, 8);
        rd->voices = ipc_in_u32(r, 0x10);
        rd->sinks = ipc_in_u32(r, 0x14);
        rd->effects = ipc_in_u32(r, 0x18);
        rd->revision = ipc_in_u32(r, 0x30);
        if (!rd->sample_rate || !rd->sample_count || rd->sample_count > 4096 || rd->voices > 4096 ||
            rd->mix_buffers > MAX_MIX_BUFFERS || !rd->mix_buffers) {
            free(rd);
            return 0x6A899u;
        }
        rd->nres = rd->voices;
        rd->vs = calloc(rd->voices ? rd->voices : 1, sizeof *rd->vs);
        rd->res = calloc(rd->nres ? rd->nres : 1, sizeof *rd->res);
        rd->mix = calloc((size_t)rd->mix_buffers * rd->sample_count, sizeof *rd->mix);
        rd->pcm = calloc((size_t)rd->sample_count * 2, sizeof *rd->pcm);
        rd->final_volume = 1.0f;
        rd->sink_inputs[0] = 0;
        rd->sink_inputs[1] = rd->mix_buffers > 1 ? 1 : 0;
        if (!rd->vs || !rd->res || !rd->mix || !rd->pcm) {
            free(rd->vs); free(rd->res); free(rd->mix); free(rd->pcm); free(rd);
            return RC_OUT_OF_MEMORY;
        }
        rd->event = kevent_new("audio renderer frame");
        LOGI(SUB_AUDIO, "audio renderer: %u Hz, %u samples per frame, %u mix buffers, %u voices, %u sinks, %u effects, %.4s",
             rd->sample_rate, rd->sample_count, rd->mix_buffers, rd->voices, rd->sinks, rd->effects, (const char *)r->in + 0x30);
        if ((rd->revision & 0x00FFFFFF) != (REV_MAGIC & 0x00FFFFFF))
            LOGW(SUB_AUDIO, "unexpected audio renderer revision 0x%08X", rd->revision);
        if (!(o = ipc_object_new("audren::IAudioRenderer", renderer_handle, rd))) {
            kevent_unref(rd->event);
            free(rd->vs); free(rd->res); free(rd->mix); free(rd->pcm); free(rd);
            return RC_OUT_OF_MEMORY;
        }
        o->destroy = renderer_destroy;
        ipc_out_object(r, o);
        return 0;
    }
    case 1: {   /* GetWorkBufferSize: generous; the game only allocates it and passes it back */
        uint64_t voices = ipc_in_u32(r, 0x10), mixes = ipc_in_u32(r, 8), samples = ipc_in_u32(r, 4);
        ipc_out_u64(r, ((0x40000 + voices * 0x1000 + mixes * samples * 4 * 4) + 0xFFF) & ~0xFFFull);
        return 0;
    }
    case 2: case 4: out_iface(r, "audren::IAudioDevice", device_handle); return 0;
    default: return ipc_unwritten(r);
    }
}

hos_object *service_audren(struct kernel *k, const char *name)
{
    (void)k;
    (void)name;
    return ipc_object_new("audren:u", audren_handle, NULL);
}
