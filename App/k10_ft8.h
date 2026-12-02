/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_FT8_PORT_H
#define K10_FT8_PORT_H

#include "ft8_rx.h"

bool K10_FT8_Start(void);
void K10_FT8_Stop(void);
bool K10_FT8_Poll(void);
bool K10_FT8_Active(void);
void K10_FT8_SetBin(unsigned bin);
unsigned K10_FT8_Bin(void);
const char *K10_FT8_Status(void);
const char *K10_FT8_Message(unsigned index);

#endif
