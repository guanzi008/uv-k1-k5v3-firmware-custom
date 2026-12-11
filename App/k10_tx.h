/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_TX_H
#define K10_TX_H

#include "radio.h"

bool K10_TX_PttEdge(bool raw);
#ifdef K10PRO_CPS_APRS
bool K10_TX_SendCpsPacket(const uint8_t *packet, unsigned length);
#endif
void K10_TX_StartPtt(void);
bool K10_TX_StartAlarm(void);
bool K10_TX_SendBeacon(void);
bool K10_TX_SendMessage(const char *recipient, const char *text);
#ifdef K10PRO_APRS_REPLY
bool K10_TX_AprsReplyAllowed(void);
bool K10_TX_SendAprsReply(const char *recipient, const char *text);
bool K10_TX_RetryMessage(void);
#endif
bool K10_TX_PacketActive(void);
bool K10_TX_Active(void);
void K10_TX_Service(void);
void K10_TX_Tick10ms(void);
void K10_TX_Shutdown(void);
void K10_TX_Stop(void);

#ifdef ENABLE_VOX
uint16_t K10_TX_ArmVox(ModulationMode_t mode);
void K10_TX_VoxEvents(uint16_t events);
bool K10_TX_VoxListening(void);
#endif

#endif
