/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_ALARM_H
#define K10_ALARM_H

#include "driver/keyboard.h"

void K10_AlarmStart(void);
bool K10_AlarmActive(void);
bool K10_AlarmKey(KEY_Code_t key, bool pressed);
void K10_AlarmTick(void);

#endif
