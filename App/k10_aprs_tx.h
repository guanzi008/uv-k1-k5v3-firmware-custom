/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_APRS_TX_H
#define K10_APRS_TX_H

#include <stdbool.h>
#include <stdint.h>

bool K10_APRS_PrepareBeacon(uint32_t now, bool automatic);
bool K10_APRS_PrepareMessage(const char *recipient, const char *text, bool automatic);
#ifdef K10PRO_CPS_APRS
bool K10_APRS_PrepareCpsPacket(const uint8_t *packet, unsigned length);
#endif
#ifdef K10PRO_APRS_REPLY
bool K10_APRS_PrepareRetry(const uint8_t *saved, unsigned length);
#endif
bool K10_APRS_BeaconDue(uint32_t now);
void K10_APRS_BeginPacket(uint32_t now);
bool K10_APRS_PollPacket(uint32_t now);
void K10_APRS_StopPacket(void);
uint8_t K10_APRS_TxMenu(void);
const char *K10_APRS_MessageResult(void);
void K10_APRS_CompanionPosition(const uint8_t body[28]);

#endif
