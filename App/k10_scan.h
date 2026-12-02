/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_SCAN_H
#define K10_SCAN_H

#include <stdbool.h>
#include <stdint.h>

void K10_SCAN_Init(void);
void K10_SCAN_Reset(uint16_t home);
bool K10_SCAN_Contains(uint8_t list, uint16_t channel);
bool K10_SCAN_HasMembers(uint8_t list);
uint16_t K10_SCAN_Next(uint16_t current, int8_t direction);

#endif
