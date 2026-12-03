/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_GNSS_PORT_H
#define K10_GNSS_PORT_H

#include "k10/nmea/gnss.h"

bool K10_GNSS_Start(void);
void K10_GNSS_Stop(void);
bool K10_GNSS_Enabled(void);
void K10_GNSS_Tick10ms(void);
bool K10_GNSS_Poll(void);
bool K10_GNSS_Fix(struct gnss_fix *fix);
uint32_t K10_GNSS_FixAge(void);
unsigned K10_GNSS_Dimension(void);
#ifdef K10PRO_TX
struct aprs_position;
bool K10_GNSS_AprsPosition(struct aprs_position *position);
#endif

#endif
