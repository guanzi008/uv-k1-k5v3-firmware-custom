/* SPDX-License-Identifier: MIT */
#ifndef K10_SIGNALING_H
#define K10_SIGNALING_H

#include "radio.h"

enum K10_SIGNAL_Mode { K10_SIGNAL_OFF, K10_SIGNAL_DTMF, K10_SIGNAL_5TONE };

uint16_t K10_SIGNAL_Configure(const VFO_Info_t *vfo);
void K10_SIGNAL_Stop(void);
void K10_SIGNAL_Decode(void);
bool K10_SIGNAL_QualifyAudio(bool qualified, bool scanning);
void K10_SIGNAL_Ring500ms(void);
void K10_SIGNAL_DismissRing(void);
const char *K10_SIGNAL_Text(void);
const char *K10_SIGNAL_Prefix(void);

#endif
