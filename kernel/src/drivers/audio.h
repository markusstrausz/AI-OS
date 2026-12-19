#pragma once

#include <stdint.h>

int  audio_init(void);
int  audio_has_ac97(void);
const char *audio_driver_name(void);
void audio_play_tone(uint32_t freq_hz, uint32_t duration_ms);
void audio_play_chime(void);

int  audio_play_pcm_async(const int16_t *samples, uint32_t frames, uint32_t sample_rate, uint32_t channels);
int  audio_is_busy(void);
void audio_stop(void);
void audio_set_volume(uint32_t vol_0_100);
