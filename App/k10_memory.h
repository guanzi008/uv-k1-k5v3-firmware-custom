/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_MEMORY_H
#define K10_MEMORY_H

#include <stdbool.h>
#include <stdint.h>

enum { K10_PICTURE_BASE = 0x45000u, K10_PICTURE_BYTES = 1032u };
bool K10_MEMORY_PictureValid(const uint8_t *header);
bool K10_MEMORY_WritePicture(uint32_t address, const uint8_t *data, uint16_t size, const void *owner);
bool K10_MEMORY_Recover(void);
#ifdef K10PRO_TX
bool K10_MEMORY_TransmitReady(void);
#endif
bool K10_MEMORY_TargetSector(uint32_t sector);
bool K10_MEMORY_WriteChannel(uint16_t channel, const uint8_t record[64]);
bool K10_MEMORY_DeleteBlock(uint32_t address, const uint8_t *attributes, uint16_t size, bool phone);
bool K10_MEMORY_WriteConfig(uint32_t address, const uint8_t *data, uint16_t size);
bool K10_MEMORY_WriteAprsRx(uint32_t address, bool enabled);
bool K10_MEMORY_WriteAprsPage(uint32_t address, const uint8_t page[256]);

static inline bool K10_MEMORY_AprsSector(uint32_t sector)
{
    return sector >= 0x22000u && sector < 0x2e000u;
}

static inline bool K10_MEMORY_ConfigSector(uint32_t sector)
{
    return sector == 0x10000u || sector == 0x12000u || sector == 0x13000u ||
           sector == 0x15000u || sector == 0x16000u || sector == 0x1a000u ||
           sector == 0x1e000u ||
           (sector >= 0x2e000u && sector < 0x32000u);
}

#endif
