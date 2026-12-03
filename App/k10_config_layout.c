/* SPDX-License-Identifier: MIT */
/* Derived from uv-k10pro-firmware v7/board/cps_layout.c.
 * Copyright (c) 2026 UV-K10 Pro firmware contributors. */
#include "k10_config_layout.h"

#include <string.h>

#include "k10_channels.h"
#include "k10_memory.h"

enum {
    K10_SETTINGS_VFO = 0x10000,
    K10_SETTINGS_RADIO = 0x12000,
    K10_SETTINGS_GENERAL = 0x13000,
    K10_SETTINGS_BOOKMARKS = 0x15000,
    K10_SETTINGS_CONTACTS = 0x1a000,
    K10_SETTINGS_APRS = 0x1e000,
    K10_SETTINGS_MESSAGES = 0x2e000,
    K10_SETTINGS_DEVICE_NAME = 0x14060,
    CHANNEL_COUNT = MR_CHANNELS_MAX,
    WEATHER_FIRST = FREQ_CHANNEL_LAST + 1,
    WEATHER_COUNT = 10,
};

/* 正常 PC 帧固定 128 字节对齐。地址与表的长度用页号保存，末页保留官方精确长度。 */
enum K10_ConfigGroup K10_CONFIG_PcGroup(uint32_t address, unsigned count)
{
    static const struct { uint16_t first; uint8_t pages, last, group; } tables[] = {
        {0x10000u / 128,   7, 128, CPS_VFO},       {0x12000u / 128, 23,  16, CPS_RADIO},
        {0x13000u / 128,   3,  40, CPS_GENERAL},   {0x15000u / 128,  1,  16, CPS_BOOKMARKS},
        {0x16000u / 128,  32, 128, CPS_SCAN},      {0x1a000u / 128,  3, 128, CPS_CONTACTS},
        {0x1a800u / 128,   3, 128, CPS_CONTACTS},  {0x1e000u / 128,  2, 128, CPS_APRS},
        {0x2e000u / 128, 128, 128, CPS_MESSAGES},
        {K10_PICTURE_BASE / 128, 9, 8, CPS_PICTURE}
    };
    if (address % 128u)
        return CPS_NO_GROUP;
    unsigned page = address / 128u;
    for (unsigned i = 0; i < sizeof tables / sizeof *tables; ++i) {
        unsigned index = page - tables[i].first;
        if (index < tables[i].pages) {
            unsigned expected = index + 1u == tables[i].pages ? tables[i].last : 128u;
            return count == expected ? tables[i].group : CPS_NO_GROUP;
        }
    }
    return CPS_NO_GROUP;
}

static uint32_t config_word(const uint8_t *data)
{
    uint32_t word;
    memcpy(&word, data, sizeof word);
    return word;
}

/* 原厂一般设置的可写字段按偏移分组。每字节对应连续八个偏移，最低位为组内首字节。 */
static const uint8_t general_fields[] = {
    0xff, 0xfb, 0xff, 0x7f, 0xfb, 0xfb, 0x0d, 0x00,  /* 0–63 */
    0x0f, 0x00, 0x07, 0x00, 0x3f, 0xff, 0xff, 0xff,  /* 64–127 */
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,  /* 128–191 */
    0xff, 0x00, 0x00, 0xff, 0xff, 0xff, 0x3f,  /* 192–247 */
};

static bool field_bit(const uint8_t *bits, unsigned offset)
{
    return (bits[offset / 8u] >> (offset % 8u)) & 1u;
}

/* 手机 K8 的整条记录和原厂公开表中的子字段。 */
enum K10_ConfigGroup K10_CONFIG_PhoneGroup(uint32_t address, unsigned count)
{
    if (!count || count > 128u)
        return CPS_NO_GROUP;
    if (address >= K10_SETTINGS_VFO && address < K10_SETTINGS_VFO + 14u*64u &&
        count == 64 && !(address % 64u))
        return CPS_VFO;
    if (address - K10_SETTINGS_BOOKMARKS < 16u && !(address & 1u) && count == 2)
        return CPS_BOOKMARKS;
    if (address == K10_SETTINGS_DEVICE_NAME && count == 16)
        return CPS_DEVICE_NAME;
    if (address - K10_SETTINGS_MESSAGES < 64u * 256u &&
        (((address & 255u) == 0 && count == 4) || ((address & 255u) == 24 && count == 56)))
        return CPS_MESSAGES;
    if (address >= K10_SETTINGS_CONTACTS && address < K10_SETTINGS_CONTACTS + 0x980u) {
        unsigned pos = (address - K10_SETTINGS_CONTACTS) % 0x800u;
        if (count == 24 && pos < 16u*24u && pos % 24u == 0)
            return CPS_CONTACTS;
    }
    /* Android sends individual fields inside these PC-public tables.
     * Writes still pass the same reserved-byte and value checks. */
    if (address - K10_SETTINGS_GENERAL <= 296u - count)
        return CPS_GENERAL;
    if (address - K10_SETTINGS_APRS <= 256u - count)
        return CPS_APRS;
    if (address >= K10_SETTINGS_RADIO + 256u && address < K10_SETTINGS_RADIO + 2832u) {
        unsigned offset = address-K10_SETTINGS_RADIO-256u;
        unsigned band = offset < 1536u ? offset/512u : 3u;
        unsigned field = band == 3u ? offset-1536u : offset%512u;
        if (count == 1 && field < (band == 0u ? 4u : 8u))
            return CPS_RADIO;
        unsigned size = band == 3u ? 1032u : 264u;
        if (field >= 8u && field-8u < size && !( (field-8u) % 128u) &&
            count == (field-8u + 128u <= size ? 128u : size-(field-8u)))
            return CPS_RADIO;
    }
    return CPS_NO_GROUP;
}

/* 以官方 CPS 的具名字段为依据。未识别的保留位须与原机一致。 */
static bool vfo_valid(unsigned band, const uint8_t *data, const uint8_t *current, unsigned count)
{
    for (unsigned pos = 0; pos < count; pos += 64, data += 64, current += 64) {
        if (data[22] != current[22] || memcmp(data+24, current+24, 16) ||
            memcmp(data+56, current+56, 4) || memcmp(data+62, current+62, 2))
            return false;
        uint32_t units = config_word(data);
        if (units != config_word(current) &&
            (units < 2500000u || units > 58000000u || K10_CHANNEL_StockBand(units) != band))
            return false;
    }
    return true;
}

/* FM/LW/MW 各占一个 512 B 间隔，实际结构为 8 + 33*8；最后 SW 为 8 + 129*8。 */
static bool radio_reserved(unsigned position)
{
    if (position < 256)
        return position != 0;
    position -= 256;
    unsigned relative = position < 1536 ? position % 512u : position - 1536u;
    return (position < 1536 && relative >= 272) || (relative >= 8 && relative % 8u == 5);
}

bool K10_CONFIG_BroadcastFrequency(unsigned group, uint32_t word)
{
    /* 原厂 0x0801E748–0x0801E76C，以 10 Hz 为单位。 */
    static const uint32_t limits[4][2] = {
        {7600000,10800000}, {15000,51999}, {52000,179990}, {180000,3000000}
    };
    return group < 4 && word >= limits[group][0] && word <= limits[group][1];
}

static bool radio_block_valid(unsigned offset, const uint8_t *data, const uint8_t *old, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        unsigned pos = offset + i;
        if (radio_reserved(pos) && data[i] != old[i])
            return false;
    }
    if (offset == 0 && data[0] != old[0] && data[0] > 3)
        return false;
    if (count == 1) {
        unsigned field = offset >= 1792 ? offset-1792 : (offset-256u) % 512u;
        return field == 0 ? data[0] <= 1 : field != 1 || data[0] < (offset >= 1792 ? 128u : 32u);
    }
    for (unsigned i = 0; i < count && offset + i >= 256; i += 8) {
        unsigned pos = offset + i - 256;
        unsigned band = pos < 1536 ? pos / 512 : 3;
        unsigned field = band < 3 ? pos % 512 : pos - 1536;
        if (!field) {
            if ((data[i] != old[i] && data[i] > 1) ||
                (data[i+1] != old[i+1] && data[i+1] >= (band == 3 ? 128 : 32)))
                return false;
        } else if (band == 3 || field < 272) {
            uint32_t hz10 = config_word(data+i);
            if (hz10 != config_word(old+i) && hz10 && hz10 != UINT32_MAX &&
                !K10_CONFIG_BroadcastFrequency(band, hz10))
                return false;
        }
    }
    return true;
}

static bool general_field(unsigned i)
{
    /* 凭证、受保护的遥控状态及保留区没有写入口。区间端点与 CPS_GEN_INFO 一致。 */
    return i >= sizeof general_fields * 8u || field_bit(general_fields, i);
}

static unsigned index_at(const uint8_t *p) { return p[0] | (unsigned)p[1] << 8; }

static bool bookmarks_valid(unsigned offset, const uint8_t *data, const uint8_t *old, unsigned count)
{
    for (unsigned byte = 0; byte < count; byte += 2u) {
        unsigned i = (offset + byte)/2u;
        unsigned value = index_at(data + byte);
        if (value == index_at(old + byte) || value == UINT16_MAX)
            continue;
        unsigned lower = i >= 6 ? WEATHER_FIRST : i == 2 || i == 3 ? CHANNEL_COUNT : 0;
        unsigned upper = i >= 6 || i < 2 ? WEATHER_FIRST + WEATHER_COUNT :
                         i == 2 || i == 3 ? WEATHER_FIRST : CHANNEL_COUNT;
        if (value < lower || value >= upper)
            return false;
    }
    return true;
}

static bool scan_record_valid(const uint8_t *data, const uint8_t *old)
{
    if (memcmp(data+20,old+20,4) || memcmp(data+120,old+120,8))
        return false;
    for (unsigned i = 16; i < 120; i += 2) {
        unsigned value = index_at(data+i);
        if ((i == 20 || i == 22) || value == index_at(old+i) || value < CHANNEL_COUNT ||
            value == UINT16_MAX || (i < 20 && value == 0x5a5a))
            continue;
        return false;
    }
    return true;
}

static bool same_value(const uint8_t *data, unsigned count, uint8_t value)
{
    for (unsigned i = 0; i < count; ++i)
        if (data[i] != value)
            return false;
    return true;
}

static bool contact_valid(unsigned offset, const uint8_t *data, const uint8_t *old, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        uint8_t c = data[i];
        if (c == old[i] || c == 0 || c == 0xff)
            continue;
        if ((offset+i) % 24u < 16u) {
            if (c < 32 || c == 127)
                return false;
        } else if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || c == '*' || c == '#'))
            return false;
    }
    return true;
}

static bool aprs_valid(unsigned offset, const uint8_t *data, const uint8_t *old, unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        if ((offset + i < 3 || offset + i == 39) && data[i] != old[i])
            return false;
    /* 八个预设频点是普通 RF 配置。0 和全一均用于未选台。 */
    const unsigned first = MAX(offset, 168u);
    const unsigned last = MIN(offset + count, 200u);
    if (first < last && ((first | last) & 3u))
        return false;
    for (unsigned pos = first; pos < last; pos += 4) {
        uint32_t units = config_word(data + pos - offset);
        if (units != config_word(old + pos - offset) && units && units != UINT32_MAX &&
            (units > 58000000u || K10_CHANNEL_StockBand(units) >= BAND_N_ELEM))
            return false;
    }
    return true;
}

static bool message_padding(unsigned i) { return (i >= 4u && i < 24u) || i >= 72u; }

static bool message_character(uint8_t value)
{
    return value == 0 || value >= 32;
}

static bool message_valid(uint32_t address, const uint8_t *data, const uint8_t *old, unsigned count)
{
    if ((address & 255u) == 24u && count == 56u) {
        for (unsigned i = 0; i < count; ++i)
            if (data[i] != old[i] && !message_character(data[i]))
                return false;
        return true;
    }
    bool fresh = same_value(old,count,0xff);
    bool cleared = same_value(data,count,0xff);
    if (address % 256u)
        return !memcmp(data,old,count) || (fresh && same_value(data,count,0)) ||
               (cleared && same_value(old,count,0));
    uint32_t idx = config_word(data);
    if (idx != config_word(old) && idx >= 64 && !cleared)
        return false;
    for (unsigned i = 4; i < count; ++i) {
        if (data[i] == old[i])
            continue;
        if (message_padding(i)) {
            if (!(fresh && data[i] == 0) && !(cleared && old[i] == 0))
                return false;
        } else if (!message_character(data[i]))
            return false;
    }
    return true;
}

bool K10_CONFIG_Valid(enum K10_ConfigGroup group, uint32_t address, const uint8_t *data,
                      const uint8_t *old, unsigned count)
{
    if (group == CPS_VFO) {
        if (!vfo_valid((address - K10_SETTINGS_VFO) / 128u, data, old, count))
            return false;
    } else if (group == CPS_RADIO) {
        if (!radio_block_valid(address - K10_SETTINGS_RADIO, data, old, count))
            return false;
    } else if (group == CPS_BOOKMARKS) {
        if (!bookmarks_valid(address-K10_SETTINGS_BOOKMARKS,data,old,count))
            return false;
    } else if (group == CPS_SCAN) {
        if (!scan_record_valid(data,old))
            return false;
    } else if (group == CPS_CONTACTS) {
        unsigned table = address < K10_SETTINGS_CONTACTS + 0x800u ? K10_SETTINGS_CONTACTS :
                         K10_SETTINGS_CONTACTS + 0x800u;
        return contact_valid(address-table,data,old,count);
    } else if (group == CPS_APRS) {
        return aprs_valid(address-K10_SETTINGS_APRS,data,old,count);
    } else if (group == CPS_MESSAGES) {
        return message_valid(address,data,old,count);
    } else if (group == CPS_DEVICE_NAME) {
        return contact_valid(0, data, old, count);
    } else if (group == CPS_GENERAL) {
        for (unsigned i = 0; i < count; ++i)
            if (data[i] != old[i] && !general_field(address - K10_SETTINGS_GENERAL + i))
                return false;
    }
    return true;
}
