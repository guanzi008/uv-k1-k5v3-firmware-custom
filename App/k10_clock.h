/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_CLOCK_H
#define K10_CLOCK_H

#include <stdbool.h>
#include <stdint.h>

bool K10_ClockVisible(void);
void K10_ClockToggle(void);
bool K10_ClockText(char text[9]);
bool K10_ClockRead(uint32_t *seconds);

#endif
