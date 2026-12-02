/* SPDX-License-Identifier: MIT */
#ifndef K10_CW_H
#define K10_CW_H

#include <stdbool.h>
#include <stdint.h>

bool K10_CW_Start(void);
bool K10_CW_Active(void);
bool K10_CW_Poll(void);
void K10_CW_Stop(void);
void K10_CW_SetWpm(unsigned wpm);
unsigned K10_CW_Wpm(void);
unsigned K10_CW_Pitch(void);
const char *K10_CW_Text(void);
const char *K10_CW_Status(void);

#endif
