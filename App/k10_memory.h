/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_MEMORY_H
#define K10_MEMORY_H

#include <stdbool.h>
#include <stdint.h>

bool K10_MEMORY_Recover(void);
bool K10_MEMORY_WriteChannel(uint16_t channel, const uint8_t record[64]);
bool K10_MEMORY_DeleteBlock(uint32_t address, const uint8_t *attributes, uint16_t size);

#endif
