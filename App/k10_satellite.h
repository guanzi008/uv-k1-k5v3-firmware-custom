/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_SATELLITE_H
#define K10_SATELLITE_H

#include "k10/satellite/doppler.h"

bool K10_Sat_Start(void);
void K10_Sat_Stop(void);
bool K10_Sat_Active(void);
bool K10_Sat_Poll(void);
const struct doppler_look *K10_Sat_Look(void);
const char *K10_Sat_Status(void);

#endif
