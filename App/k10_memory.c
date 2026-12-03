/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_memory.h"

#include <stddef.h>
#include <string.h>

#include "driver/py25q16.h"
#include "k10_bands.h"

enum {
    CHANNELS = 999,
    RECORD = 64,
    ATTRIBUTES = 0x11000,
    SECTOR = 4096,
    PAGE = 256,
    OWNER = 0xc4000,
    HEADER = 0xc5000,
    IMAGE = 0xc6000,
    MAGIC = 0x344b3130,
};
static const uint8_t signature[16] = "K10F4-MEMORY-1";
static const void *picture_owner;
static uint16_t picture_next;

struct journal {
    uint32_t magic, count;
    uint32_t sector[2], old_crc[2], new_crc[2], header_crc;
    uint8_t committed, started, done;
};

struct change {
    uint32_t address;
    const uint8_t *data;
    uint16_t count;
};

static uint32_t crc_update(uint32_t crc, const uint8_t *data, unsigned count)
{
    while (count--) {
        crc ^= *data++;
        for (unsigned i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0);
    }
    return crc;
}

static bool erased(const uint8_t *data, unsigned count)
{
    while (count--)
        if (*data++ != UINT8_MAX)
            return false;
    return true;
}

static bool blank_sector(uint32_t address)
{
    uint8_t page[PAGE];
    for (unsigned offset = 0; offset < SECTOR; offset += PAGE) {
        PY25Q16_ReadBuffer(address + offset, page, sizeof(page));
        if (!erased(page, sizeof(page)))
            return false;
    }
    return true;
}

static bool erase_if_used(uint32_t address)
{
    return blank_sector(address) || (PY25Q16_K10EraseSector(address) && blank_sector(address));
}

static bool program(uint32_t address, const uint8_t *data, uint16_t count)
{
    uint8_t verify[PAGE];
    if (!PY25Q16_K10ProgramPage(address, data, count))
        return false;
    PY25Q16_ReadBuffer(address, verify, count);
    return memcmp(verify, data, count) == 0;
}

static bool clear_stage(void)
{
    picture_owner = NULL;
    picture_next = 0;
    /* Once the verified target is durable, it is safe to lose the journal. */
    return erase_if_used(HEADER) && erase_if_used(IMAGE) && erase_if_used(IMAGE + SECTOR);
}

static bool finish_transaction(void)
{
    const uint8_t done = 0;
    return program(HEADER + offsetof(struct journal, done), &done, 1) && clear_stage();
}

static uint32_t crc_sector(uint32_t address)
{
    uint8_t page[PAGE];
    uint32_t crc = UINT32_MAX;
    for (unsigned offset = 0; offset < SECTOR; offset += PAGE) {
        PY25Q16_ReadBuffer(address + offset, page, sizeof(page));
        crc = crc_update(crc, page, sizeof(page));
    }
    return ~crc;
}

bool K10_MEMORY_TargetSector(uint32_t sector)
{
    return !(sector & (SECTOR - 1u)) &&
           (sector < 0x10000u || sector == ATTRIBUTES || sector == 0x14000u || sector == K10_PICTURE_BASE ||
            K10_MEMORY_ConfigSector(sector) || K10_MEMORY_AprsSector(sector));
}

static bool write_image(uint32_t address, uint32_t image)
{
    uint8_t page[PAGE];
    if (!erase_if_used(address))
        return false;
    for (unsigned offset = 0; offset < SECTOR; offset += PAGE) {
        PY25Q16_ReadBuffer(image + offset, page, sizeof(page));
        if (!erased(page, sizeof(page)) && !program(address + offset, page, sizeof(page)))
            return false;
    }
    return true;
}

static bool recover_owned(void)
{
    struct journal saved;
    PY25Q16_ReadBuffer(HEADER, &saved, sizeof(saved));
    if (saved.committed != 0 || saved.done == 0)
        return clear_stage();
    if (saved.magic != MAGIC || saved.count == 0 || saved.count > 2 ||
        saved.header_crc != ~crc_update(UINT32_MAX, (const uint8_t *)&saved, offsetof(struct journal, header_crc)) ||
        (saved.count == 2 && saved.sector[0] == saved.sector[1]))
        return false;

    bool complete = true;
    for (unsigned i = 0; i < saved.count; ++i) {
        if (!K10_MEMORY_TargetSector(saved.sector[i]))
            return false;
        const uint32_t current = crc_sector(saved.sector[i]);
        if (current == saved.new_crc[i])
            continue;
        complete = false;
        if ((saved.started != 0 && current != saved.old_crc[i]) ||
            crc_sector(IMAGE + i * SECTOR) != saved.new_crc[i])
            return false;
    }
    if (complete)
        return finish_transaction();

    const uint8_t zero = 0;
    if (saved.started && !program(HEADER + offsetof(struct journal, started), &zero, 1))
        return false;
    for (unsigned i = 0; i < saved.count; ++i) {
        if (crc_sector(saved.sector[i]) != saved.new_crc[i] &&
            (!write_image(saved.sector[i], IMAGE + i * SECTOR) ||
             crc_sector(saved.sector[i]) != saved.new_crc[i]))
            return false;
    }
    return finish_transaction();
}

bool K10_MEMORY_Recover(void)
{
    uint8_t owner[sizeof(signature)];
    PY25Q16_ReadBuffer(OWNER, owner, sizeof(owner));
    if (erased(owner, sizeof(owner)))
        return true;
    return memcmp(owner, signature, sizeof(owner)) == 0 && PY25Q16_K10DetectWritableNor() && recover_owned();
}

static bool acquire(void)
{
    uint8_t owner[sizeof(signature)];
    PY25Q16_ReadBuffer(OWNER, owner, sizeof(owner));
    if (!memcmp(owner, signature, sizeof(owner)))
        return recover_owned();
    return erased(owner, sizeof(owner)) && blank_sector(OWNER) && blank_sector(HEADER) &&
           blank_sector(IMAGE) && blank_sector(IMAGE + SECTOR) &&
           program(OWNER, signature, sizeof(signature));
}

static bool prepare_image(const struct change *change, struct journal *saved, unsigned index)
{
    uint8_t page[PAGE];
    uint32_t old = UINT32_MAX, next = UINT32_MAX;
    const uint32_t sector = change->address & ~(SECTOR - 1u);
    const uint32_t end = change->address + change->count;
    for (unsigned offset = 0; offset < SECTOR; offset += PAGE) {
        const uint32_t begin = sector + offset;
        PY25Q16_ReadBuffer(begin, page, sizeof(page));
        old = crc_update(old, page, sizeof(page));
        const uint32_t from = change->address > begin ? change->address : begin;
        const uint32_t until = end < begin + PAGE ? end : begin + PAGE;
        if (from < until) {
            if (change->data)
                memcpy(page + from - begin, change->data + from - change->address, until - from);
            else
                PY25Q16_ReadBuffer(IMAGE + SECTOR + from - change->address, page + from - begin, until - from);
        }
        next = crc_update(next, page, sizeof(page));
        if (!erased(page, sizeof(page)) && !program(IMAGE + index * SECTOR + offset, page, sizeof(page)))
            return false;
    }
    saved->sector[index] = sector;
    saved->old_crc[index] = ~old;
    saved->new_crc[index] = ~next;
    return true;
}

static bool commit_changes(const struct change *changes, unsigned count)
{
    struct journal saved = {.magic = MAGIC, .count = count};
    for (unsigned i = 0; i < count; ++i)
        if (!prepare_image(changes + i, &saved, i))
            return false;
    saved.header_crc = ~crc_update(UINT32_MAX, (const uint8_t *)&saved, offsetof(struct journal, header_crc));
    const uint8_t committed = 0;
    return program(HEADER, (const uint8_t *)&saved, offsetof(struct journal, committed)) &&
           program(HEADER + offsetof(struct journal, committed), &committed, 1) && recover_owned();
}

static bool apply(const struct change *changes, unsigned count)
{
    return PY25Q16_K10DetectWritableNor() && acquire() && commit_changes(changes, count);
}

bool K10_MEMORY_PictureValid(const uint8_t *header)
{
    return !memcmp(header, "\x5a\x5a\xbc\x9a\x00\x04", 6);
}

bool K10_MEMORY_WritePicture(uint32_t address, const uint8_t *data, uint16_t size, const void *owner)
{
    const uint32_t offset = address - K10_PICTURE_BASE;
    if (offset >= K10_PICTURE_BYTES || (offset & 127u) || size != (offset < 1024u ? 128u : 8u))
        return false;
    if (!offset) {
        if (!K10_MEMORY_PictureValid(data) || !PY25Q16_K10DetectWritableNor() || !acquire())
            return false;
        picture_owner = owner;
        picture_next = 0;
    }
    const uint32_t staging = IMAGE + SECTOR + offset;
    if (picture_owner != owner || offset != picture_next) {
        uint8_t previous[128];
        const bool staged = picture_owner == owner && offset < picture_next;
        if (!staged && offset != 1024u)
            return false;
        PY25Q16_ReadBuffer(staged ? staging : address, previous, size);
        return !memcmp(previous, data, size);
    }
    if (!program(staging, data, size))
        return false;
    picture_next += size;
    if (picture_next != K10_PICTURE_BYTES)
        return true;
    // The existing journal now publishes the staged picture as one sector update.
    const struct change change = {K10_PICTURE_BASE, NULL, K10_PICTURE_BYTES};
    picture_owner = NULL;
    picture_next = 0;
    return commit_changes(&change, 1);
}

bool K10_MEMORY_WriteChannel(uint16_t channel, const uint8_t record[64])
{
    if (channel >= CHANNELS || !K10_MEMORY_Recover())
        return false;
    const uint32_t frequency = record[0] | (uint32_t)record[1] << 8 | (uint32_t)record[2] << 16 |
                               (uint32_t)record[3] << 24;
    const unsigned band = K10_CHANNEL_StockBand(frequency);
    if (band >= K10_STOCK_BAND_COUNT)
        return false;
    uint8_t old_attribute, previous[RECORD];
    PY25Q16_ReadBuffer(ATTRIBUTES + channel, &old_attribute, 1);
    const uint8_t attribute = (old_attribute == UINT8_MAX ? 0u : old_attribute & 0xf0u) | band;
    PY25Q16_ReadBuffer(channel * RECORD, previous, sizeof(previous));
    if (old_attribute == attribute && !memcmp(previous, record, sizeof(previous)))
        return true;
    const struct change changes[] = {
        {channel * RECORD, record, RECORD},
        {ATTRIBUTES + channel, &attribute, 1},
    };
    return apply(changes, 2);
}

bool K10_MEMORY_DeleteBlock(uint32_t address, const uint8_t *attributes, uint16_t size, bool phone)
{
    if (address < ATTRIBUTES || address >= ATTRIBUTES + CHANNELS || !size || size > 128 ||
        !K10_MEMORY_Recover())
        return false;
    uint8_t old[128];
    PY25Q16_ReadBuffer(address, old, size);
    bool changed = false;
    for (unsigned i = 0; i < size; ++i) {
        if (old[i] == attributes[i])
            continue;
        if (address + i >= ATTRIBUTES + CHANNELS)
            return false;
        /* Android derives the band byte again after sending the channel.
         * Keep the upper nibble already present in the stock NOR. */
        if (phone && attributes[i] < K10_STOCK_BAND_COUNT && (old[i] & 15u) == attributes[i])
            continue;
        if (attributes[i] != UINT8_MAX)
            return false;
        old[i] = UINT8_MAX;
        changed = true;
    }
    if (!changed)
        return true;
    const struct change change = {address, old, size};
    return apply(&change, 1);
}

bool K10_MEMORY_WriteConfig(uint32_t address, const uint8_t *data, uint16_t size)
{
    const uint32_t sector = address & ~(SECTOR - 1u);
    const bool fm_bank = address == 0x12100u && size == 272u;
    if (!size || (size > 128 && !fm_bank) || size > SECTOR - (address - sector) ||
        (!K10_MEMORY_ConfigSector(sector) && !(address == 0x14060u && size == 16u)) ||
        !K10_MEMORY_Recover())
        return false;
    const struct change change = {address, data, size};
    return apply(&change, 1);
}

bool K10_MEMORY_WriteAprsPage(uint32_t address, const uint8_t page[256])
{
    if ((address % PAGE) || !K10_MEMORY_AprsSector(address) || (page[3] & 0x80) ||
        !K10_MEMORY_Recover() || !PY25Q16_K10DetectWritableNor())
        return false;

    uint8_t old[PAGE];
    PY25Q16_ReadBuffer(address, old, sizeof(old));
    if (!erased(old, sizeof(old))) {
        if (!memcmp(old, page, sizeof(old)))
            return true;
        const struct change change = {address, page, PAGE};
        return apply(&change, 1);
    }

    /* Stock readers skip entries whose sequence still has bit 31 set.
     * Publish it only after verifying the payload and the other sequence bits. */
    uint8_t sequence[4];
    memcpy(sequence, page, sizeof(sequence));
    sequence[3] |= 0x80;
    return program(address + 4, page + 4, PAGE - 4) &&
           program(address, sequence, sizeof(sequence)) &&
           program(address + 3, page + 3, 1);
}
