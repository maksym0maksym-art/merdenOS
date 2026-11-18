
#ifndef MERDEN_SPEAKER_API_H
#define MERDEN_SPEAKER_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void sound_init(void);
int sound_play(uint32_t frequency);
void sound_stop(void);

#ifdef __cplusplus
}
#endif

#endif
