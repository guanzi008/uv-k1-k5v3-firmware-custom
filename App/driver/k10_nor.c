/* SPDX-License-Identifier: Apache-2.0 */
#include "driver/py25q16.h"
#include "k10_nor_layout.h"

#include <string.h>

/* Keep a single CRC-32 routine for the stock journal, App storage and loader. */
__attribute__((noinline, noclone))
uint32_t K10_NOR_CrcUpdate(uint32_t crc, const uint8_t *data, unsigned count)
{
    while (count--) {
        crc ^= *data++;
        for (unsigned i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0);
    }
    return crc;
}

bool PY25Q16_K10Blank(uint32_t address, uint32_t length)
{
    uint8_t page[K10_NOR_PAGE];
    while (length) {
        const unsigned count = length > sizeof(page) ? sizeof(page) : length;
        PY25Q16_ReadBuffer(address, page, count);
        for (unsigned i = 0; i < count; ++i)
            if (page[i] != UINT8_MAX)
                return false;
        address += count;
        length -= count;
    }
    return true;
}

bool PY25Q16_K10EraseVerified(uint32_t address)
{
    return PY25Q16_K10Blank(address, K10_NOR_SECTOR) ||
           (PY25Q16_K10EraseSector(address) && PY25Q16_K10Blank(address, K10_NOR_SECTOR));
}

bool PY25Q16_K10ProgramVerified(uint32_t address, const uint8_t *data, uint16_t length)
{
    uint8_t verify[K10_NOR_PAGE];
    if (!PY25Q16_K10ProgramPage(address, data, length))
        return false;
    PY25Q16_ReadBuffer(address, verify, length);
    return memcmp(verify, data, length) == 0;
}
