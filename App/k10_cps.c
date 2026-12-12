/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_cps.h"
#include "k10_config_layout.h"
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
#include "k10_app_storage.h"
#include "apps/app_overlay.h"
#endif
#ifdef K10PRO_TX
#include "k10_aprs_tx.h"
#endif
#ifdef K10PRO_CPS_APRS
#include "k10_tx.h"
#endif

#include <string.h>

#include "driver/py25q16.h"
#include "k10_memory.h"
#include "misc.h"
#ifdef ENABLE_USB
#include "driver/vcp.h"
#endif

enum { BLOCK = 128, RECORD = 64, MEMORIES = 999, ATTRIBUTES = 0x11000 };
enum { CPS_READ_END = 0x1ff000u };
enum { HELLO = 0x02bc, READ = 0x02c3, WRITE = 0x02c5, MODULE_INFO = 0x0320, MODULE_READY = 0x0322, MODULE_LINK = 0x0323 };
static const uint8_t whitening[] = {
    0x16, 0x6c, 0x14, 0xe6, 0x2e, 0x91, 0x0d, 0x40, 0x21, 0x35, 0xd5, 0x40, 0x13, 0x03, 0xe9, 0x80
};
static bool memories_changed;
static uint8_t config_changes;

bool K10_CPS_TakeMemoryChanges(void)
{
    const bool changed = memories_changed;
    memories_changed = false;
    return changed;
}

uint8_t K10_CPS_TakeConfigChanges(void)
{
    const uint8_t changed = config_changes;
    config_changes = 0;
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
    return PY25Q16_K10Blank(0x18000u, 16) && PY25Q16_K10Blank(0x17000u, 4);
}

static enum K10_ConfigGroup config_group(uint32_t address, unsigned count, bool phone)
{
    const enum K10_ConfigGroup group = K10_CONFIG_PcGroup(address, count);
    if (group == CPS_NO_GROUP && phone)
        return K10_CONFIG_PhoneGroup(address, count);
    return group;
}

static bool read_allowed(uint32_t address, unsigned count)
{
    /* Both programming transports read the stock window after a successful
     * protection check at HELLO. An individual READ never crosses its end. */
    return count && count <= BLOCK && address <= CPS_READ_END - count;
}

void K10_CPS_Reset(struct k10_cps_stream *stream, enum K10_BT_State bluetooth)
{
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    if (bluetooth == K10_BT_OFF)
        K10_APP_Cancel();
#endif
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
        return K10_MEMORY_DeleteBlock(address, data, count, true);
    const unsigned left = ATTRIBUTES + MEMORIES - address;
    return !(address % BLOCK) && (count == BLOCK || (phone && count == (left < BLOCK ? left : BLOCK))) &&
           K10_MEMORY_DeleteBlock(address, data, count, phone);
}

static bool write_config(uint32_t address, unsigned count, const uint8_t *data, bool phone,
                         const struct k10_cps_stream *stream)
{
    const enum K10_ConfigGroup group = config_group(address, count, phone);
    if (group == CPS_PICTURE)
        return K10_MEMORY_WritePicture(address, data, count, stream);
    if (group == CPS_NO_GROUP || !K10_MEMORY_Recover())
        return false;
    uint8_t old[BLOCK];
    PY25Q16_ReadBuffer(address, old, count);
    if (!memcmp(data, old, count))
        return true;
    if (!K10_CONFIG_Valid(group, address, data, old, count) ||
        !K10_MEMORY_WriteConfig(address, data, count))
        return false;
    static const uint8_t changes[] = {
        [CPS_VFO] = K10_CPS_CONFIG_RF,
        [CPS_GENERAL] = K10_CPS_CONFIG_GENERAL,
        [CPS_BOOKMARKS] = K10_CPS_CONFIG_BOOKMARKS,
        [CPS_SCAN] = K10_CPS_CONFIG_SCAN,
        [CPS_CONTACTS] = K10_CPS_CONFIG_RF,
        [CPS_APRS] = K10_CPS_CONFIG_RF,
        [CPS_MESSAGES] = 0,
        [CPS_DEVICE_NAME] = 0,
    };
    config_changes |= changes[group];
    return true;
}

static unsigned handle(struct k10_cps_stream *stream, uint8_t *body, unsigned size)
{
    const bool phone = stream->bluetooth != K10_BT_OFF;
    const unsigned command = le16(body);
    const unsigned payload = le16(body + 2);
    const bool hello = command == HELLO && size == 28 && (payload == 24u || payload == 4u);
    if (phone && size != payload + 4u && !hello)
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
    if (phone && stream->bluetooth != K10_BT_LINKED && !hello)
        return 0;

    if (hello) {
        /* Some PHY module revisions deliver the first App HELLO before the
         * connection notification. A validated HELLO also starts a session. */
        if (phone)
            stream->bluetooth = K10_BT_LINKED;
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
        /* Workbench-specific marker. A refused session can report its state
         * without exposing any stock records or accepting slot commands. */
        const bool workbench = !phone && le32(body + 24) == 0x4130314bu;
        if (!phone)
            K10_APP_Cancel();
#endif
        stream->connected = K10_CPS_AccessAllowed();
        stream->session = stream->connected ? le32(body + 4) : 0;
        if (!stream->connected && !phone
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
            && !workbench
#endif
        )
            return 0;
#ifdef K10PRO_TX
        if (stream->connected)
            K10_APRS_CompanionPosition(body);
#endif
        memset(body, 0, 56);
        put16(body, HELLO + 1);
        put16(body + 2, 52);
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
        if (workbench) {
            memcpy(body + 4, "K10F4", 5);
            body[20] = 1;
            body[21] = !stream->connected;
            const uint32_t capabilities = APP_GetCapabilities();
            put16(body + 22, capabilities);
            put16(body + 24, capabilities >> 16);
        } else
#endif
        if (phone) {
            /* Numeric K8 wire version for the factory Android client. */
            memcpy(body + 4, "8.01.49", 7);
            body[20] = !stream->connected;
        } else {
            memcpy(body + 4, "8.01.F4HWN", 10);
        }
        return 56;
    }
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    if (!phone && stream->connected && command >= 0x0780 && command <= 0x078a)
        return K10_CPS_AccessAllowed() ? K10_APP_Command(stream->session, body, size) : 0;
#endif
#ifdef K10PRO_CPS_APRS
    if (!phone && command == 0x02ddu && size == 136u && payload == 132u) {
        const bool sent = stream->connected && K10_CPS_AccessAllowed() &&
                          K10_TX_SendCpsPacket(body + 8, le16(body + 4));
        put16(body, 0x02de);
        put16(body + 2, 4);
        body[4] = !sent;
        memset(body + 5, 0, 3);
        return 8;
    }
#endif
    const bool write = command == WRITE;
    if ((!write && command != READ) || !stream->connected ||
        size != (write ? 144u : 16u) || payload != (phone && write ? 140u : 12u) ||
        le16(body + 10) != (phone && write ? 1u : 0u) || le32(body + 12) != stream->session)
        return 0;
    const uint32_t address = le32(body + 4);
    const unsigned count = le16(body + 8);
    if (write) {
        if (address < 0x10000u || (address >= ATTRIBUTES && address < ATTRIBUTES + MEMORIES)) {
            if (!write_memory(address, count, body + 16, phone))
                return 0;
            memories_changed = true;
        } else if (!write_config(address, count, body + 16, phone, stream)) {
            return 0;
        }
        gSerialConfigCountDown_500ms = 1;
        put16(body, WRITE + 1);
        put16(body + 2, 4);
        return 8;
    }
    if (!read_allowed(address, count))
        return 0;
    PY25Q16_ReadBuffer(address, body + 12, count);
    put16(body, READ + 1);
    put16(body + 2, 8u + count);
    return 12u + count;
}

static void wrap_reply(struct k10_cps_stream *stream, unsigned size, bool whitened)
{
    uint8_t *const frame = stream->frame;
    uint8_t *const body = frame + 4;
    put16(frame + 2, size);
    put16(body + size, stream->bluetooth == K10_BT_OFF ? UINT16_MAX : checksum(body, size));
    if (whitened)
        xor_frame(body, size + 2u);
    body[size + 2] = 0xdc;
    body[size + 3] = 0xba;
    stream->reply_length = size + 8u;
}

#ifdef K10PRO_APRS_NOTIFICATIONS
void K10_CPS_ReportAprs(struct k10_cps_stream *stream, const uint8_t *packet, unsigned length)
{
    enum { PAYLOAD = 4 + K10_CPS_APRS_REPORT_BYTES };
    uint8_t *const body = stream->frame + 4;
    put16(stream->frame, 0xcdab);
    put16(body, 0x02e1);
    put16(body + 2, PAYLOAD);
    put16(body + 4, length);
    put16(body + 6, 0);
    memcpy(body + 8, packet, length);
    memset(body + 8 + length, 0, K10_CPS_APRS_REPORT_BYTES - length);
    wrap_reply(stream, PAYLOAD + 4, false);
}
#endif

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
    wrap_reply(stream, size, whitened);
}

#ifdef ENABLE_USB
static uint32_t usb_generation, usb_tail;

bool K10_CPS_UsbHasInput(void)
{
    const uint32_t tail = cdc_acm_k10_generation == usb_generation ? usb_tail : cdc_acm_k10_session_start;
    return cdc_acm_k10_open && cdc_acm_rx_total != tail;
}

void K10_CPS_PollUsb(void)
{
    static struct k10_cps_stream stream;
    static bool submitted;
    const uint32_t current = cdc_acm_k10_generation;
    if (current != usb_generation) {
        usb_generation = current;
        usb_tail = cdc_acm_k10_session_start;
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
    if (head - usb_tail > VCP_RX_BUF_SIZE) {
        usb_tail = head;
        K10_CPS_Reset(&stream, K10_BT_OFF);
        return;
    }
    while (usb_tail != head && !stream.reply_length && usb_generation == cdc_acm_k10_generation)
        K10_CPS_Receive(&stream, VCP_RxBuf[usb_tail++ % VCP_RX_BUF_SIZE]);
    if (cdc_acm_rx_total - usb_tail > VCP_RX_BUF_SIZE) {
        usb_tail = cdc_acm_rx_total;
        K10_CPS_Reset(&stream, K10_BT_OFF);
        return;
    }
    if (stream.reply_length && usb_generation == cdc_acm_k10_generation)
        submitted = cdc_acm_k10_submit(stream.frame, stream.reply_length);
}
#endif
