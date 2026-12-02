/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_AUDIO_H
#define K10_AUDIO_H

#include <stdbool.h>
#include <stdint.h>

enum { K10_AUDIO_SAMPLES = 96 };
bool K10_Audio_Start(void);
void K10_Audio_Stop(void);
bool K10_Audio_Active(void);
bool K10_Audio_Poll(void);
bool K10_Audio_Fault(void);
unsigned K10_Audio_Peak(void);
int K10_Audio_Take(int16_t samples[K10_AUDIO_SAMPLES]);

#endif
