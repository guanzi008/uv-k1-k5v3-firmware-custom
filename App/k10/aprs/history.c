/* SPDX-License-Identifier: MIT */
/* Record layout and cursor rules from uv-k10pro-firmware v7/board/aprs_history.c.
 * Copyright (c) 2026 UV-K10 Pro firmware contributors. */
#include "history.h"

#include <limits.h>
#include <string.h>

#include "driver/py25q16.h"
#include "k10_clock.h"
#include "k10_gnss.h"
#include "k10_memory.h"

enum { SLOTS = 64, PAGE = 256, RAW = 24, MAX_RAW = 231, QUEUE_SIZE = 2 };

static struct queued_record {
    uint8_t page[PAGE];
    enum aprs_history ring;
} pending[QUEUE_SIZE];
static uint8_t head, count;

struct cursor {
    uint32_t sequence;
    unsigned slot, count;
};

static uint32_t address(enum aprs_history ring, unsigned slot)
{
    return 0x22000u + ((unsigned)ring * SLOTS + slot) * PAGE;
}

static struct cursor latest(enum aprs_history ring)
{
    struct cursor cursor = {0};
    if ((unsigned)ring > APRS_OUTBOX)
        return cursor;
    bool gap = false;
    for (unsigned slot = 0; slot < SLOTS; ++slot) {
        uint32_t sequence;
        PY25Q16_ReadBuffer(address(ring, slot), &sequence, sizeof(sequence));
        if (sequence > INT32_MAX)
            break;
        ++cursor.count;
        if (slot && sequence != ((cursor.sequence + 1u) & INT32_MAX))
            gap = true;
        if (!gap) {
            cursor.sequence = sequence;
            cursor.slot = slot;
        }
    }
    return cursor;
}

unsigned aprs_history_count(enum aprs_history ring)
{
    return latest(ring).count;
}

bool aprs_history_read(enum aprs_history ring, unsigned age, struct aprs_packet *packet)
{
    const struct cursor cursor = latest(ring);
    if (age >= cursor.count)
        return false;
    uint8_t page[PAGE + 1];
    PY25Q16_ReadBuffer(address(ring, (cursor.slot - age) % SLOTS), page, PAGE);
    uint8_t *frame = page + RAW;
    const uint8_t *end = memchr(frame, 0, MAX_RAW + 1u);
    if (!end)
        return false;
    const unsigned length = end - frame;
    const uint16_t fcs = aprs_fcs(frame, length);
    frame[length] = fcs;
    frame[length + 1] = fcs >> 8;
    if (!aprs_unpack(packet, frame, length + 2))
        return false;
    if (ring == APRS_OUTBOX) {
        memcpy(packet->sender, page + 8, 9);
        packet->sender[9] = 0;
    }
    return true;
}

unsigned aprs_history_queue(enum aprs_history ring, const char *station, unsigned kind,
                            const uint8_t *frame, unsigned wire_length)
{
    if (count == QUEUE_SIZE || (unsigned)ring > APRS_OUTBOX || kind > 7 ||
        wire_length < 19 || wire_length > APRS_FRAME_MAX)
        return 0;
    struct queued_record *record = &pending[(head + count) % QUEUE_SIZE];
    record->ring = ring;
    uint8_t *page = record->page;
    memset(page, 0, PAGE);
    uint32_t timestamp = 0;
    if (!K10_ClockRead(&timestamp)) {
        struct gnss_fix fix;
        if (K10_GNSS_Fix(&fix)) {
#ifdef K10_GNSS_FIXED
            timestamp = fix.utc_seconds;
#else
            if (fix.utc_s >= 0 && fix.utc_s <= UINT32_MAX)
                timestamp = (uint32_t)fix.utc_s;
#endif
        }
    }
    memcpy(page + 4, &timestamp, sizeof(timestamp));
    for (unsigned i = 0; i < 9 && station[i]; ++i)
        page[8 + i] = station[i];
    page[20] = kind;
    memset(page + 21, 0xff, 3);
    const unsigned length = wire_length - 2u;
    memcpy(page + RAW, frame, length > MAX_RAW ? MAX_RAW : length);
    return ++count;
}

bool aprs_history_pending(void)
{
    return count != 0;
}

bool aprs_history_flush(void)
{
    if (!count)
        return true;
    struct queued_record *record = &pending[head];
    head = (head + 1) % QUEUE_SIZE;
    --count;
    if (!K10_MEMORY_Recover())
        return false;
    const struct cursor cursor = latest(record->ring);
    const unsigned slot = cursor.count ? (cursor.slot + 1u) % SLOTS : 0;
    const uint32_t sequence = cursor.count ? (cursor.sequence + 1u) & INT32_MAX : 0;
    memcpy(record->page, &sequence, sizeof(sequence));
    return K10_MEMORY_WriteAprsPage(address(record->ring, slot), record->page);
}
