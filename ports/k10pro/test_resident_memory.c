/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_memory.h"
#include "k10_nor_layout.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { ATTR = 0x11000, APRS = 0x22000, OWNER = K10_NOR_JOURNAL_OWNER, SECTOR = K10_NOR_SECTOR };
static uint8_t simulated[K10_NOR_JOURNAL_END], initial[sizeof(simulated)], expected[sizeof(simulated)];
static unsigned mutations, cut_at;
static bool powered, writable, torn;

void PY25Q16_ReadBuffer(uint32_t address, void *buffer, uint32_t size)
{
    assert(address <= sizeof(simulated) && size <= sizeof(simulated) - address);
    if (powered)
        memcpy(buffer, simulated + address, size);
    else
        memset(buffer, 0xff, size);
}

bool PY25Q16_K10DetectWritableNor(void)
{
    return powered && writable;
}

static bool mutate(void)
{
    if (!powered)
        return false;
    if (++mutations == cut_at) {
        powered = false;
        return false;
    }
    return true;
}

bool PY25Q16_K10EraseSector(uint32_t address)
{
    assert(address % SECTOR == 0 && address + SECTOR <= sizeof(simulated) && address != OWNER);
    const unsigned count = torn && mutations + 1 == cut_at ? SECTOR / 2 : SECTOR;
    memset(simulated + address, 0xff, count);
    return mutate();
}

bool PY25Q16_K10ProgramPage(uint32_t address, const uint8_t *data, uint16_t count)
{
    assert(count && count <= 256u - address % 256u && address + count <= sizeof(simulated));
    const unsigned written = torn && mutations + 1 == cut_at ? count / 2 : count;
    for (unsigned i = 0; i < written; ++i) {
        assert((simulated[address + i] & data[i]) == data[i]);
        simulated[address + i] &= data[i];
    }
    return mutate();
}

static void reset(void)
{
    memcpy(simulated, initial, sizeof(simulated));
    cut_at = mutations = 0;
    powered = writable = true;
    torn = false;
}

static unsigned test_config_cuts(uint32_t address, const uint8_t *data, uint16_t size)
{
    reset();
    assert(K10_MEMORY_WriteConfig(address, data, size));
    const unsigned points = mutations;
    memcpy(expected, initial, sizeof(expected));
    memcpy(expected + address, data, size);
    assert(!memcmp(simulated, expected, OWNER));
    for (unsigned partial = 0; partial < 2; ++partial)
        for (unsigned point = 1; point <= points; ++point) {
            reset();
            torn = partial;
            cut_at = point;
            assert(!K10_MEMORY_WriteConfig(address, data, size));
            powered = true;
            cut_at = 0;
            if (partial && point == 1)
                assert(!K10_MEMORY_Recover() && !memcmp(simulated, initial, OWNER));
            else {
                assert(K10_MEMORY_Recover());
                assert(!memcmp(simulated, initial, OWNER) || !memcmp(simulated, expected, OWNER));
            }
        }
    return 2 * points;
}

static bool upload_picture(const uint8_t *picture)
{
    for (unsigned offset = 0; offset < K10_PICTURE_BYTES; offset += 128) {
        const unsigned count = offset == 1024u ? 8u : 128u;
        if (!K10_MEMORY_WritePicture(K10_PICTURE_BASE + offset, picture + offset, count, picture))
            return false;
    }
    return true;
}

static void test_picture(void)
{
    uint8_t picture[K10_PICTURE_BYTES];
    memset(picture, 0x57, sizeof picture);
    memcpy(picture, "\x5a\x5a\xbc\x9a\x00\x04\x00\x00", 8);
    memset(initial + K10_PICTURE_BASE, 0x35, SECTOR);
    memcpy(initial + K10_PICTURE_BASE, picture, 8);
    memcpy(expected, initial, sizeof expected);
    memcpy(expected + K10_PICTURE_BASE, picture, sizeof picture);
    reset();
    assert(upload_picture(picture));
    const unsigned points = mutations;
    assert(!memcmp(simulated, expected, OWNER));

    for (unsigned partial = 0; partial < 2; ++partial)
        for (unsigned point = 1; point <= points; ++point) {
            reset();
            torn = partial;
            cut_at = point;
            assert(!upload_picture(picture));
            powered = true;
            cut_at = 0;
            if (partial && point == 1) {
                assert(!K10_MEMORY_Recover() && !memcmp(simulated, initial, OWNER));
            } else {
                assert(K10_MEMORY_Recover());
                assert(!memcmp(simulated, initial, OWNER) || !memcmp(simulated, expected, OWNER));
            }
        }

    reset();
    assert(K10_MEMORY_WritePicture(K10_PICTURE_BASE, picture, 128, picture));
    assert(!K10_MEMORY_WritePicture(K10_PICTURE_BASE + 128, picture + 128, 128, expected));
    const uint8_t beep = 1;
    assert(K10_MEMORY_WriteConfig(0x13010, &beep, 1));
    assert(!K10_MEMORY_WritePicture(K10_PICTURE_BASE + 128, picture + 128, 128, picture));
    assert(!memcmp(simulated + K10_PICTURE_BASE, initial + K10_PICTURE_BASE, SECTOR));
    printf("K10 memory picture: %u full/torn power interruptions and competing transfers passed\n", 2 * points);
}

static void test_aprs(void)
{
    uint8_t page[256];
    memset(page, 0x42, sizeof(page));
    memset(initial + APRS, 0xff, SECTOR);
    initial[APRS - 1] = 0x5a;
    initial[APRS + SECTOR] = 0xa5;
    reset();
    assert(K10_MEMORY_WriteAprsPage(APRS, page) && mutations == 3);
    memcpy(expected, initial, sizeof(expected));
    memcpy(expected + APRS, page, sizeof(page));
    assert(!memcmp(simulated, expected, sizeof(expected)));
    for (unsigned partial = 0; partial < 2; ++partial)
        for (unsigned point = 1; point <= 3; ++point) {
            reset();
            torn = partial;
            cut_at = point;
            assert(!K10_MEMORY_WriteAprsPage(APRS, page));
            powered = true;
            cut_at = 0;
            /* A visible sequence always has its complete original body. */
            assert((simulated[APRS + 3] & 0x80) || !memcmp(simulated + APRS, page, sizeof(page)));
            assert(!memcmp(simulated, initial, APRS));
            assert(!memcmp(simulated + APRS + sizeof(page), initial + APRS + sizeof(page),
                           sizeof(initial) - APRS - sizeof(page)));
            assert(K10_MEMORY_WriteAprsPage(APRS, page));
            assert(!memcmp(simulated, expected, OWNER));
        }

    memset(initial + APRS, 0x35, SECTOR);
    reset();
    assert(K10_MEMORY_WriteAprsPage(APRS, page));
    const unsigned points = mutations;
    memcpy(expected, initial, sizeof(expected));
    memcpy(expected + APRS, page, sizeof(page));
    assert(!memcmp(simulated, expected, OWNER));
    for (unsigned partial = 0; partial < 2; ++partial)
        for (unsigned point = 1; point <= points; ++point) {
            reset();
            torn = partial;
            cut_at = point;
            assert(!K10_MEMORY_WriteAprsPage(APRS, page));
            powered = true;
            cut_at = 0;
            if (!(partial && point == 1))
                assert(K10_MEMORY_Recover());
            assert(!memcmp(simulated, initial, OWNER) || !memcmp(simulated, expected, OWNER));
        }
    reset();
    assert(!K10_MEMORY_WriteAprsPage(APRS - 256, page));
    assert(!K10_MEMORY_WriteAprsPage(APRS + 1, page));
    assert(!K10_MEMORY_WriteAprsPage(0x2e000, page));
    assert(!K10_MEMORY_WriteConfig(APRS, page, 128));
    page[3] |= 0x80;
    assert(!K10_MEMORY_WriteAprsPage(APRS, page));
    assert(!mutations);
    printf("K10 memory: 6 APRS append and %u APRS overwrite power interruption cases passed\n", 2 * points);
}

static uint32_t crc32(const uint8_t *data, unsigned size)
{
    uint32_t crc = UINT32_MAX;
    while (size--) {
        crc ^= *data++;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0);
    }
    return ~crc;
}

static void test_legacy_migration(void)
{
    enum { OLD_OWNER = 0xc4000, OLD_HEADER = 0xc5000, OLD_IMAGE = 0xc6000, TARGET = 0x13000 };
    memcpy(initial + OLD_OWNER, "K10F4-MEMORY-1\0", 16);
    memcpy(initial + OLD_IMAGE, initial + TARGET, SECTOR);
    initial[OLD_IMAGE + 16] = 7;
    uint32_t header[] = {0x344b3130, 1, TARGET, 0, crc32(initial + TARGET, SECTOR), 0,
                         crc32(initial + OLD_IMAGE, SECTOR), 0, 0};
    header[8] = crc32((const uint8_t *)header, sizeof(header) - sizeof(header[0]));
    memcpy(initial + OLD_HEADER, header, sizeof(header));
    initial[OLD_HEADER + sizeof(header)] = 0;
    initial[OLD_HEADER + sizeof(header) + 1u] = 0;
    memset(initial + TARGET + 512, 0xff, 512); /* Old build had already started. */
    reset();
    assert(K10_MEMORY_Recover());
    const unsigned points = mutations;
    assert(points > 16);
    memcpy(expected, initial, sizeof(expected));
    memcpy(expected + TARGET, initial + OLD_IMAGE, SECTOR);
    assert(!memcmp(simulated, expected, OWNER));

    for (unsigned partial = 0; partial <= 1; ++partial)
        for (unsigned point = 1; point <= points; ++point) {
            reset();
            torn = partial;
            cut_at = point;
            assert(!K10_MEMORY_Recover());
            powered = true;
            cut_at = 0;
            if (partial && point == 1)
                assert(!K10_MEMORY_Recover() && !memcmp(simulated, initial, OWNER));
            else
                assert(K10_MEMORY_Recover() && !memcmp(simulated, expected, OWNER));
        }
    reset();
    assert(K10_MEMORY_Recover());
    const uint8_t later = 9;
    assert(K10_MEMORY_WriteConfig(TARGET + 16, &later, 1));
    assert(K10_MEMORY_Recover() && simulated[TARGET + 16] == later);
    assert(!memcmp(simulated + OLD_OWNER, initial + OLD_OWNER, 4 * SECTOR));
    printf("K10 legacy journal: %u migration power interruptions and one-time replay passed\n", 2 * points);
}

int main(void)
{
    memset(initial, 0xff, sizeof(initial));
    memset(initial, 0x35, 2 * SECTOR);
    memset(initial + ATTR, 0x53, 2 * SECTOR);
    reset();

    uint8_t record[64] = {0};
    const uint32_t units = 43507500;
    for (unsigned i = 0; i < 4; ++i)
        record[i] = units >> (8u * i);
    assert(K10_MEMORY_WriteChannel(1, record));
    assert(simulated[ATTR + 1] == 0x55);
    const unsigned points = mutations;
    assert(points > 40);
    memcpy(expected, simulated, sizeof(expected));
    assert(!memcmp(expected + 64, record, sizeof(record)));
    for (unsigned point = 1; point <= points; ++point) {
        reset();
        cut_at = point;
        assert(!K10_MEMORY_WriteChannel(1, record));
        powered = true;
        cut_at = 0;
        assert(K10_MEMORY_Recover());
        assert(!memcmp(simulated, initial, OWNER) || !memcmp(simulated, expected, OWNER));
    }
    for (unsigned point = 1; point <= points; ++point) {
        reset();
        torn = true;
        cut_at = point;
        assert(!K10_MEMORY_WriteChannel(1, record));
        powered = true;
        cut_at = 0;
        if (point == 1) {
            /* An interrupted ownership claim never touched the user's records. */
            assert(!K10_MEMORY_Recover() && !memcmp(simulated, initial, OWNER));
        } else {
            assert(K10_MEMORY_Recover());
            assert(!memcmp(simulated, initial, OWNER) || !memcmp(simulated, expected, OWNER));
        }
    }

    reset();
    simulated[OWNER + 20] = 0x81;
    assert(!K10_MEMORY_WriteChannel(1, record) && !mutations);
    reset();
    writable = false;
    assert(!K10_MEMORY_WriteChannel(1, record) && !mutations);
    reset();
    uint8_t attributes[128];
    memcpy(attributes, initial + ATTR, sizeof(attributes));
    attributes[0] = 0xff;
    assert(K10_MEMORY_DeleteBlock(ATTR, attributes, sizeof(attributes), false));
    assert(simulated[ATTR] == 0xff && !memcmp(simulated, initial, 64));
    const unsigned after_delete = mutations;
    attributes[1] = 0;
    assert(!K10_MEMORY_DeleteBlock(ATTR, attributes, sizeof(attributes), false) && mutations == after_delete);
    assert(!K10_MEMORY_WriteChannel(999, record));

    const uint32_t config = 0x13080;
    uint8_t payload[128];
    memset(payload, 0x56, sizeof(payload));
    memset(initial + 0x13000, 0x35, 3 * SECTOR);
    const unsigned config_cuts = test_config_cuts(config, payload, sizeof(payload));
    reset();
    assert(!K10_MEMORY_WriteConfig(0x13ffc, payload, sizeof(payload)));
    assert(!K10_MEMORY_WriteConfig(0x14000, payload, sizeof(payload)));
    assert(!K10_MEMORY_WriteConfig(0x17000, payload, sizeof(payload)));
    assert(!K10_MEMORY_WriteConfig(0x20000, payload, sizeof(payload)));
    assert(!mutations);
    printf("K10 memory: %u channel and %u configuration full/torn power interruption cases passed\n",
           2 * points, config_cuts);

    uint8_t bank[272];
    memset(bank, 0x78, sizeof bank);
    memset(initial + 0x12000, 0x51, SECTOR);
    const unsigned bank_cuts = test_config_cuts(0x12100u, bank, sizeof bank);
    reset();
    assert(!K10_MEMORY_WriteConfig(0x12101u, bank, sizeof bank));
    assert(!K10_MEMORY_WriteConfig(0x12100u, bank, sizeof bank - 1u));
    assert(!mutations);
    printf("K10 memory FM: %u full/torn power interruptions recovered the complete old or new bank\n", bank_cuts);
    test_aprs();
    test_picture();
    test_legacy_migration();
}
