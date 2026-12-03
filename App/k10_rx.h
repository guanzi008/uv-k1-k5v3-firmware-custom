/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_RX_H
#define K10_RX_H

#include "radio.h"

bool K10_RX_SetAudioProfile(ModulationMode_t mode, bool narrow);
void K10_RX_RestoreAudio(void);
void K10_RX_Configure(VFO_Info_t *vfo);
void K10_RX_ConfigureFrequency(VFO_Info_t *vfo, uint32_t nominal);
void K10_RX_Stop(void);
bool K10_RX_IsTuned(void);
unsigned K10_RX_CwPitch(void);
bool K10_RX_CarrierPresent(void);
#ifdef K10PRO_TX
bool K10_RX_Ready(void);
#endif
bool K10_RX_Poll10ms(bool listening);
bool K10_RX_TailMuted(void);
void K10_RX_RequestBeep(unsigned pitch, unsigned duration, unsigned repetitions);
void K10_RX_RequestRing(void);
void K10_RX_DismissRing(void);

#endif
