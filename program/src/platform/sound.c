#include "platform/sound.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>

static SDL_AudioStream *stream;
static uint32_t stream_rate;
static bool hidden;          /* PEN_HIDDEN: the window is hidden, nothing is played */
static FILE *wav;            /* development: PEN_AUDIO_WAV=<file.wav> also records the output */
static uint32_t wav_bytes;
static volatile float volume = 1.0f;
static volatile bool paused;

/* At most this much queued audio: beyond it, frames are dropped so sound can't fall behind. */
#define MAX_QUEUED_MS 120
/* When the queue runs dry (the first frame, or after a stall), this much silence goes in front:
   the game's frames come every 5 ms, but one can be 10-20 ms late (the mixer waits for the kernel
   lock while a frame is shown), and with nothing queued every late frame was a gap heard as a
   crackle, worst with the small device buffers of PipeWire and PulseAudio on Linux. */
#define CUSHION_MS 40

static void wav_header(FILE *f, uint32_t rate, uint32_t data)
{
    uint8_t h[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 2, 0};
    uint32_t v;
    v = 36 + data; memcpy(h + 4, &v, 4);
    memcpy(h + 24, &rate, 4);
    v = rate * 4; memcpy(h + 28, &v, 4);
    h[32] = 4; h[34] = 16;
    memcpy(h + 36, "data", 4);
    memcpy(h + 40, &data, 4);
    fseek(f, 0, SEEK_SET);
    fwrite(h, 1, sizeof h, f);
    fseek(f, 0, SEEK_END);
}

bool sound_open(char *msg, size_t cap)
{
    const char *path = getenv("PEN_AUDIO_WAV");
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        snprintf(msg, cap, "no sound: %s", SDL_GetError());
        return false;
    }
    if (path && (wav = fopen(path, "wb")) != NULL) wav_header(wav, 48000, 0);
    hidden = getenv("PEN_HIDDEN") != NULL;
    return true;
}

void sound_close(void)
{
    if (stream) SDL_DestroyAudioStream(stream);
    stream = NULL;
    stream_rate = 0;
    if (wav) {
        wav_header(wav, 48000, wav_bytes);
        fclose(wav);
        wav = NULL;
    }
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

void sound_set_volume(float v) { volume = v < 0 ? 0 : v > 1 ? 1 : v; }

void sound_set_paused(bool p)
{
    paused = p;
    if (p && stream) SDL_ClearAudioStream(stream);
}

void sound_push(const int16_t *stereo, uint32_t frames, uint32_t rate, void *user)
{
    int bytes = (int)(frames * 4);
    int16_t scaled[4096 * 2];
    (void)user;
    if (paused) return;
    if (volume < 0.999f && frames <= 4096) {
        for (uint32_t i = 0; i < frames * 2; i++) scaled[i] = (int16_t)(stereo[i] * volume);
        stereo = scaled;
    }
    if (wav) {
        fwrite(stereo, 1, (size_t)bytes, wav);
        wav_bytes += (uint32_t)bytes;
    }
    if (hidden) return;   /* the deep test: recorded, not played */
    if (rate != stream_rate) {   /* the first frame (or a new rate) opens the device stream */
        SDL_AudioSpec spec = {SDL_AUDIO_S16LE, 2, (int)rate};
        if (stream) SDL_DestroyAudioStream(stream);
        stream_rate = rate;
        stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
        if (stream) SDL_ResumeAudioStreamDevice(stream);
    }
    if (!stream) return;
    {
        int queued = SDL_GetAudioStreamQueued(stream);
        if (queued > (int)(rate * 4 / 1000 * MAX_QUEUED_MS)) return;
        if (queued <= 0) {
            static const int16_t silence[48 * 2 * 10] = {0};   /* 10 ms at 48 kHz */
            for (uint32_t n = rate * CUSHION_MS / 1000; n; ) {
                uint32_t c = n < 480 ? n : 480;
                SDL_PutAudioStreamData(stream, silence, (int)(c * 4));
                n -= c;
            }
        }
    }
    SDL_PutAudioStreamData(stream, stereo, bytes);
}
