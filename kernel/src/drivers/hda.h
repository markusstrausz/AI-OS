#ifndef AIOS_HDA_H
#define AIOS_HDA_H

#include <stdint.h>

int  hda_init(void);
int  hda_is_ready(void);
int  hda_play_pcm(const int16_t *stereo_48k, uint32_t frames);
void hda_stop(void);
int  hda_is_busy(void);
void hda_set_volume(uint32_t vol_0_100);

#endif
