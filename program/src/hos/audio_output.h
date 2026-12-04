/* Where the audio renderer's mixed frames go. The core has no audio device of its own: the program
   that runs the game (the window, with SDL3) sets an output; without one the frames are dropped. */
#ifndef PEN_HOS_AUDIO_OUTPUT_H
#define PEN_HOS_AUDIO_OUTPUT_H

#include <stdint.h>

/* Called from the audio clock thread with one frame of interleaved 16-bit stereo. */
typedef void (*audio_output_fn)(const int16_t *stereo, uint32_t frames, uint32_t rate, void *user);

/* Set before the game starts and cleared after it stopped. */
void audio_output_set(audio_output_fn fn, void *user);
void audio_output_push(const int16_t *stereo, uint32_t frames, uint32_t rate);

#endif
