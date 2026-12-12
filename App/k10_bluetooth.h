/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_BLUETOOTH_H
#define K10_BLUETOOTH_H

#include "k10_cps.h"

bool K10_Bluetooth_Start(void);
void K10_Bluetooth_Stop(void);
bool K10_Bluetooth_Poll(void);
#ifdef K10PRO_APRS_NOTIFICATIONS
void K10_Bluetooth_ReportAprs(const uint8_t *packet, unsigned length);
#endif
enum K10_BT_State K10_Bluetooth_State(void);
#ifdef K10PRO_TX
bool K10_Bluetooth_HasInput(void);
#endif
const char *K10_Bluetooth_Version(void);

#endif
