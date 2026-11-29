#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Background music: a small generative lo-fi synth (no audio files, so it also works when only the elf is
   updated). Rendered on the platform's audio thread; the setters are safe from the UI thread. */

#define AUDIO_RATE 48000

void audio_init(void);
/* fill `frames` interleaved stereo S16 frames */
void audio_render(int16_t* out, int frames, void* user);
/* fades in or out over a second or two */
void audio_set_enabled(bool on);
bool audio_enabled(void);
