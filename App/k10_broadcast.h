/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_BROADCAST_H
#define K10_BROADCAST_H

#include <stdbool.h>
#include <stdint.h>

enum { K10_BC_OFF, K10_BC_FM, K10_BC_LW, K10_BC_MW, K10_BC_SW, K10_BC_LSB, K10_BC_USB, K10_BC_BK1080 };
unsigned K10_Broadcast_LastMode(void);

bool K10_Broadcast_Active(void);
bool K10_Broadcast_SetMode(unsigned mode);
bool K10_Broadcast_Tune(unsigned frequency);
bool K10_Broadcast_SetBfo(int offset);
bool K10_Broadcast_Recall(unsigned index);
bool K10_Broadcast_Save(unsigned index);
unsigned K10_Broadcast_Presets(void);
unsigned K10_Broadcast_Preset(void);
bool K10_Broadcast_Poll(void);
bool K10_Broadcast_Pause(void);
bool K10_Broadcast_Resume(void);
bool K10_Broadcast_DecodeStart(bool ft8, unsigned pitch);
bool K10_Broadcast_DecodeActive(void);
bool K10_Broadcast_DecodeReady(void);
void K10_Broadcast_DecodeStop(void);
bool K10_Broadcast_OpenGroup(unsigned group);
bool K10_Broadcast_SaveSelection(void);
bool K10_Broadcast_SaveFM(void);
bool K10_Broadcast_ToggleMemory(void);
void K10_Broadcast_Step(int direction);
void K10_Broadcast_Stop(void);
void K10_Broadcast_Shutdown(void);
unsigned K10_Broadcast_Mode(void);
unsigned K10_Broadcast_Frequency(void);
unsigned K10_Broadcast_FmFrequency(unsigned slot);
unsigned K10_Broadcast_FmBookmark(void);
int K10_Broadcast_Bfo(void);
void K10_Broadcast_Limits(int32_t *minimum, int32_t *maximum);
const char *K10_Broadcast_Label(unsigned mode);
const char *K10_Broadcast_Status(void);

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
uint16_t K10_Broadcast_ReferenceClock(void);
bool K10_Broadcast_AppPatch(void);
bool K10_Broadcast_OpenAmGroup(unsigned group);
bool K10_Broadcast_NextSideband(void);
#endif

#endif
