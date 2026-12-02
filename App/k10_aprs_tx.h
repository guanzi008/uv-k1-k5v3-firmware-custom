/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_APRS_TX_H
#define K10_APRS_TX_H

#include <stdbool.h>
#include <stdint.h>

bool K10_APRS_PrepareBeacon(uint32_t now, bool automatic);
bool K10_APRS_BeaconDue(uint32_t now);
void K10_APRS_BeginBeacon(uint32_t now);
bool K10_APRS_PollBeacon(uint32_t now);
void K10_APRS_StopBeacon(void);
void K10_APRS_CompanionPosition(const uint8_t body[28]);

#endif
