/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_cps.h"
#ifdef K10PRO_TX
#include "k10_aprs_tx.h"
#endif

#include <string.h>

#include "driver/py25q16.h"
#include "k10_memory.h"
#ifdef ENABLE_USB
#include "driver/vcp.h"
#endif

enum { BLOCK = 128, RECORD = 64, MEMORIES = 999, ATTRIBUTES = 0x11000 };
enum { HELLO = 0x02bc, READ = 0x02c3, WRITE = 0x02c5, MODULE_INFO = 0x0320, MODULE_READY = 0x0322, MODULE_LINK = 0x0323 };
static const uint8_t whitening[] = {
    0x16, 0x6c, 0x14, 0xe6, 0x2e, 0x91, 0x0d, 0x40, 0x21, 0x35, 0xd5, 0x40, 0x13, 0x03, 0xe9, 0x80
};
static bool memories_changed;

bool K10_CPS_TakeMemoryChanges(void)
{
    const bool changed = memories_changed;
    memories_changed = false;
    return changed;
}

static uint16_t le16(const uint8_t *data)
{
    return data[0] | (uint16_t)data[1] << 8;
}

static uint32_t le32(const uint8_t *data)
{
    return le16(data) | (uint32_t)le16(data + 2) << 16;
}

static void put16(uint8_t *data, uint16_t word)
{
    data[0] = word;
    data[1] = word >> 8;
}

static uint16_t checksum(const uint8_t *data, unsigned size)
{
    uint16_t crc = UINT16_MAX;
    while (size--) {
        crc ^= *data++;
        for (unsigned i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0x8408u : 0);
    }
    return ~crc;
}

static void xor_frame(uint8_t *data, unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        data[i] ^= whitening[i & 15u];
}

bool K10_CPS_AccessAllowed(void)
{
    uint8_t flags[16];
    PY25Q16_ReadBuffer(0x18000u, flags, sizeof(flags));
    for (unsigned i = 0; i < sizeof(flags); ++i)
        if (flags[i] != UINT8_MAX)
            return false;
    PY25Q16_ReadBuffer(0x17000u, flags, 4u);
    return le32(flags) == UINT32_MAX;
}

static bool phone_read(uint32_t address, unsigned count)
{
    if (address >= 0x10000 && address < 0x10380 && count == RECORD && address % RECORD == 0)
        return true;  /* One selected VFO side. */
    if ((address == 0x15000 || address == 0x15002) && count == 2)
        return true;  /* A/B current selection. */
    if (address >= 0x1a000 && address < 0x1a980 && count == 24) {
        const unsigned offset = (address - 0x1a000) % 0x800u;
        return offset < 384 && offset % 24 == 0;
    }
    if (address >= 0x13000 && address < 0x13128) {
        const unsigned offset = address - 0x13000;
        static const uint8_t single[] = {0xff, 0x3b, 0xff, 0x3f, 0xfb, 0xdb};
        if (count == 1 && offset < 8u * sizeof(single))
            return (single[offset / 8u] >> (offset % 8u)) & 1u;
        if (count == 2)
            return offset == 14 || offset == 30 || offset == 50;
        return count == 16 && (offset == 248 || offset == 264 || offset == 280);
    }
    if (address >= 0x12100 && address < 0x12b10) {
        const unsigned relative = address - 0x12100u;
        const unsigned band = relative < 1536 ? relative / 512u : 3;
        const unsigned field = band == 3 ? relative - 1536u : relative % 512u;
        if (count == 1)
            return field < (band ? 8u : 4u);
        const unsigned payload = band == 3 ? 1032u : 264u;
        if (field >= 8 && field - 8u < payload && (field - 8u) % BLOCK == 0) {
            unsigned left = payload - (field - 8u);
            return count == (left < BLOCK ? left : BLOCK);
        }
    }
    return false;
}

static bool read_allowed(uint32_t address, unsigned count, bool phone)
{
    if (address < MEMORIES * RECORD && address % RECORD == 0 && count == RECORD)
        return true;
    if (address >= ATTRIBUTES && address < ATTRIBUTES + MEMORIES) {
        const unsigned offset = address - ATTRIBUTES;
        const unsigned left = MEMORIES - offset;
        return (phone && count == 1) || (offset % BLOCK == 0 && count == (left < BLOCK ? left : BLOCK));
    }
    if (address % BLOCK == 0) {
        static const struct { uint16_t page; uint8_t pages, last; } tables[] = {
            {0x10000 / BLOCK, 7, 128}, {0x12000 / BLOCK, 23, 16},
            {0x13000 / BLOCK, 3, 40}, {0x15000 / BLOCK, 1, 16},
            {0x16000 / BLOCK, 32, 128}, {0x1a000 / BLOCK, 3, 128},
            {0x1a800 / BLOCK, 3, 128}, {0x1e000 / BLOCK, 2, 128},
            {0x2e000 / BLOCK, 128, 128},
        };
        for (unsigned i = 0; i < sizeof(tables) / sizeof(tables[0]); ++i) {
            const unsigned page = address / BLOCK - tables[i].page;
            if (page < tables[i].pages && count == (page + 1u == tables[i].pages ? tables[i].last : BLOCK))
                return true;
        }
    }
    return phone && phone_read(address, count);
}

void K10_CPS_Reset(struct k10_cps_stream *stream, enum K10_BT_State bluetooth)
{
    memset(stream, 0, sizeof(*stream));
    stream->bluetooth = bluetooth;
}

static bool write_memory(uint32_t address, unsigned count, const uint8_t *data, bool phone)
{
    if (address < MEMORIES * RECORD && address % RECORD == 0 && count == RECORD)
        return K10_MEMORY_WriteChannel(address / RECORD, data);
    if (address < ATTRIBUTES || address >= ATTRIBUTES + MEMORIES)
        return false;
    if (count == 1 && phone)
        return K10_MEMORY_DeleteBlock(address, data, count);
    const unsigned left = ATTRIBUTES + MEMORIES - address;
    return !(address % BLOCK) && (count == BLOCK || (phone && count == (left < BLOCK ? left : BLOCK))) &&
           K10_MEMORY_DeleteBlock(address, data, count);
}

static unsigned handle(struct k10_cps_stream *stream, uint8_t *body, unsigned size)
{
    const bool phone = stream->bluetooth != K10_BT_OFF;
    const unsigned command = le16(body);
    const unsigned payload = le16(body + 2);
    if (phone && size != payload + 4u)
        return 0;
    if (phone && command == MODULE_INFO && (size == 26 || size == 28)) {
        unsigned i = 0;
        for (; i < 16 && body[4+i] >= 32 && body[4+i] <= 126; ++i)
            stream->module_version[i] = body[4+i];
        stream->module_version[i] = 0;
        if (!K10_CPS_AccessAllowed())
            return 0;
        put16(body, 0x0321);
        put16(body + 2, 20);
        PY25Q16_ReadBuffer(0x13118u, body + 4, 16);
        memset(body + 20, 0, 4);
        return 24;
    }
    if (phone && ((command == MODULE_READY && (size == 4 || size == 8)) ||
                  (command == MODULE_LINK && (size == 5 || size == 8) && body[4] <= 1))) {
        const uint8_t state = command == MODULE_LINK && body[4] ? K10_BT_LINKED : K10_BT_READY;
        if (state != stream->bluetooth || state == K10_BT_READY) {
            stream->session = 0;
            stream->connected = false;
        }
        stream->bluetooth = state;
        return 0;
    }
    if (phone && stream->bluetooth != K10_BT_LINKED)
        return 0;

    if (command == HELLO && size == 28 && payload == (phone ? 24u : 4u)) {
        stream->connected = K10_CPS_AccessAllowed();
        stream->session = stream->connected ? le32(body + 4) : 0;
        if (!stream->connected)
            return 0;
#ifdef K10PRO_TX
        K10_APRS_CompanionPosition(body);
#endif
        memset(body, 0, 56);
        put16(body, HELLO + 1);
        put16(body + 2, 52);
        memcpy(body + 4, "K10F4", 5);
        return 56;
    }
    const bool write = command == WRITE;
    if ((!write && command != READ) || !stream->connected ||
        size != (write ? 144u : 16u) || payload != (phone && write ? 140u : 12u) ||
        le16(body + 10) != (phone && write ? 1u : 0u) || le32(body + 12) != stream->session)
        return 0;
    const uint32_t address = le32(body + 4);
    const unsigned count = le16(body + 8);
    if (write) {
        if (!write_memory(address, count, body + 16, phone))
            return 0;
        memories_changed = true;
        put16(body, WRITE + 1);
        put16(body + 2, 4);
        return 8;
    }
    if (!read_allowed(address, count, phone))
        return 0;
    PY25Q16_ReadBuffer(address, body + 12, count);
    put16(body, READ + 1);
    put16(body + 2, 8u + count);
    return 12u + count;
}

void K10_CPS_Receive(struct k10_cps_stream *stream, uint8_t byte)
{
    if (stream->reply_length)
        return;
    uint8_t *frame = stream->frame;
    if (!stream->received && byte != 0xab)
        return;
    if (stream->received == 1 && byte != 0xcd) {
        stream->received = byte == 0xab;
        return;
    }
    frame[stream->received++] = byte;
    if (stream->received < 4)
        return;

    unsigned size = le16(frame + 2);
    if (size < 4 || size > sizeof(stream->frame) - 8u) {
        stream->received = 0;
        return;
    }
    if (stream->received != size + 8u)
        return;
    stream->received = 0;
    uint8_t *body = frame + 4;
    if (body[size + 2] != 0xdc || body[size + 3] != 0xba)
        return;

    bool whitened = false;
    if (stream->bluetooth == K10_BT_OFF) {
        uint16_t wire_command = le16(body);
        whitened = wire_command == 0x6eaau || (wire_command != HELLO && stream->whitened);
        if (whitened)
            xor_frame(body, size + 2u);
    }
    if (le16(body + size) != checksum(body, size))
        return;
    size = handle(stream, body, size);
    if (!size)
        return;
    stream->whitened = whitened;
    put16(frame + 2, size);
    put16(body + size, stream->bluetooth == K10_BT_OFF ? UINT16_MAX : checksum(body, size));
    if (whitened)
        xor_frame(body, size + 2u);
    body[size + 2] = 0xdc;
    body[size + 3] = 0xba;
    stream->reply_length = size + 8u;
}

#ifdef ENABLE_USB
void K10_CPS_PollUsb(void)
{
    static struct k10_cps_stream stream;
    static uint32_t generation, tail;
    static bool submitted;
    const uint32_t current = cdc_acm_k10_generation;
    if (current != generation) {
        generation = current;
        tail = cdc_acm_k10_session_start;
        K10_CPS_Reset(&stream, K10_BT_OFF);
        submitted = false;
    }
    if (!cdc_acm_k10_open)
        return;
    if (submitted) {
        if (ep_tx_busy_flag)
            return;
        submitted = false;
        stream.reply_length = 0;
    }
    const uint32_t head = cdc_acm_rx_total;
    __COMPILER_BARRIER();
    if (head - tail > VCP_RX_BUF_SIZE) {
        tail = head;
        K10_CPS_Reset(&stream, K10_BT_OFF);
        return;
    }
    while (tail != head && !stream.reply_length && generation == cdc_acm_k10_generation)
        K10_CPS_Receive(&stream, VCP_RxBuf[tail++ % VCP_RX_BUF_SIZE]);
    if (cdc_acm_rx_total - tail > VCP_RX_BUF_SIZE) {
        tail = cdc_acm_rx_total;
        K10_CPS_Reset(&stream, K10_BT_OFF);
        return;
    }
    if (stream.reply_length && generation == cdc_acm_k10_generation)
        submitted = cdc_acm_k10_submit(stream.frame, stream.reply_length);
}
#endif
