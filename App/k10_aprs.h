/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_APRS_PORT_H
#define K10_APRS_PORT_H

#include "k10/aprs/history.h"

void K10_APRS_SetMonitor(bool enabled);
bool K10_APRS_Monitor(void);
bool K10_APRS_Capturing(void);
bool K10_APRS_Poll(bool in_menu);
void K10_APRS_StopCapture(void);
const struct aprs_packet *K10_APRS_LastPacket(void);
const char *K10_APRS_Status(void);

#endif
