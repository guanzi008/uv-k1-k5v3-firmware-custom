/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_memory.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { ATTR = 0x11000, OWNER = 0xc4000, SECTOR = 4096 };
static uint8_t simulated[0xc8000], initial[sizeof(simulated)], expected[sizeof(simulated)];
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
    assert(K10_MEMORY_DeleteBlock(ATTR, attributes, sizeof(attributes)));
    assert(simulated[ATTR] == 0xff && !memcmp(simulated, initial, 64));
    const unsigned after_delete = mutations;
    attributes[1] = 0;
    assert(!K10_MEMORY_DeleteBlock(ATTR, attributes, sizeof(attributes)) && mutations == after_delete);
    assert(!K10_MEMORY_WriteChannel(999, record));

    const uint32_t config = 0x13080;
    uint8_t payload[128];
    memset(payload, 0x56, sizeof(payload));
    memset(initial + 0x13000, 0x35, 3 * SECTOR);
    reset();
    assert(K10_MEMORY_WriteConfig(config, payload, sizeof(payload)));
    const unsigned config_points = mutations;
    memcpy(expected, initial, sizeof(expected));
    memcpy(expected + config, payload, sizeof(payload));
    assert(!memcmp(simulated, expected, OWNER));
    for (unsigned partial = 0; partial < 2; ++partial)
        for (unsigned point = 1; point <= config_points; ++point) {
            reset();
            torn = partial;
            cut_at = point;
            assert(!K10_MEMORY_WriteConfig(config, payload, sizeof(payload)));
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
    assert(!K10_MEMORY_WriteConfig(0x13ffc, payload, sizeof(payload)));
    assert(!K10_MEMORY_WriteConfig(0x14000, payload, sizeof(payload)));
    assert(!K10_MEMORY_WriteConfig(0x17000, payload, sizeof(payload)));
    assert(!K10_MEMORY_WriteConfig(0x20000, payload, sizeof(payload)));
    assert(!mutations);
    printf("K10 memory: %u channel and %u configuration full/torn power interruption cases passed\n",
           2 * points, 2 * config_points);
}
