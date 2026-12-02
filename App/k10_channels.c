/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_channels.h"

#include <string.h>

#include "driver/py25q16.h"

enum {
    RECORD_BYTES = 64,
    VFO_BASE = 0x10000,
    ATTRIBUTES_BASE = 0x11000,
    BOOKMARKS_BASE = 0x15000,
    SCAN_SELECTOR_OFFSET = 0x16,
    NAME_OFFSET = 0x18,
    NAME_BYTES = 10,
    MIN_FREQUENCY = 2500000,
    MAX_FREQUENCY = 58000000,
};

static uint8_t attribute_block[64];
static uint16_t attribute_start = UINT16_MAX;
static uint8_t scan_excluded[(MR_CHANNELS_MAX + 7u) / 8u];

static uint16_t read_le16(const uint8_t *data)
{
    return data[0] | (uint16_t)data[1] << 8;
}

static uint32_t read_le32(const uint8_t *data)
{
    return read_le16(data) | (uint32_t)read_le16(data + 2) << 16;
}

void K10_CHANNEL_InvalidateAttributes(void)
{
    attribute_start = UINT16_MAX;
}

void K10_CHANNEL_ResetScanExclusions(void)
{
    memset(scan_excluded, 0, sizeof(scan_excluded));
}

void K10_CHANNEL_SetScanExcluded(uint16_t channel, bool excluded)
{
    if (channel >= MR_CHANNELS_MAX)
        return;

    unsigned bit = 1u << (channel % 8u);
    if (excluded)
        scan_excluded[channel / 8u] |= bit;
    else
        scan_excluded[channel / 8u] &= ~bit;
}

static uint8_t read_band(uint16_t channel)
{
    if (channel > FREQ_CHANNEL_LAST)
        return UINT8_MAX;

    const uint16_t start = channel & ~(sizeof(attribute_block) - 1u);
    if (start != attribute_start) {
        PY25Q16_ReadBuffer(ATTRIBUTES_BASE + start, attribute_block, sizeof(attribute_block));
        attribute_start = start;
    }
    return attribute_block[channel - start] & 0x0f;
}

void K10_CHANNEL_ReadAttributes(uint16_t channel, ChannelAttributes_t *attributes)
{
    const uint8_t band = read_band(channel);
    attributes->__val = UINT16_MAX;
    if (band >= BAND_N_ELEM)
        return;

    *attributes = (ChannelAttributes_t){.band = band, .scanlist = SCAN_LIST_MODE_ALL};
    if (channel < MR_CHANNELS_MAX) {
        attributes->scanlist = K10_CHANNEL_ReadScanSelector(channel);
        attributes->exclude = (scan_excluded[channel / 8u] >> (channel % 8u)) & 1u;
    }
}

void K10_CHANNEL_RestoreBookmarks(EEPROM_Config_t *settings)
{
    uint8_t bookmarks[12];
    PY25Q16_ReadBuffer(BOOKMARKS_BASE, bookmarks, sizeof(bookmarks));
    for (unsigned side = 0; side < 2; ++side) {
        const uint8_t *data = bookmarks + side * 2u;
        const uint16_t current = read_le16(data);
        const uint16_t vfo = read_le16(data + 4);
        const uint16_t memory = read_le16(data + 8);
        if (IS_FREQ_CHANNEL(vfo))
            settings->FreqChannel[side] = vfo;
        if (memory < MR_CHANNELS_MAX)
            settings->MrChannel[side] = memory;
        if (IS_FREQ_CHANNEL(current))
            settings->FreqChannel[side] = current;
        settings->ScreenChannel[side] = current < MR_CHANNELS_MAX ? current : settings->FreqChannel[side];
    }
}

static uint32_t decode_frequency(const uint8_t *data)
{
    const uint32_t frequency = read_le32(data);
    return frequency >= MIN_FREQUENCY && frequency <= MAX_FREQUENCY ? frequency : 0;
}

uint32_t K10_CHANNEL_ReadFrequency(uint16_t channel)
{
    if (channel >= MR_CHANNELS_MAX || read_band(channel) >= BAND_N_ELEM)
        return 0;

    uint8_t raw[4];
    PY25Q16_ReadBuffer(channel * RECORD_BYTES, raw, sizeof(raw));
    return decode_frequency(raw);
}

uint8_t K10_CHANNEL_ReadScanSelector(uint16_t channel)
{
    if (channel >= MR_CHANNELS_MAX || read_band(channel) >= BAND_N_ELEM)
        return 0;

    uint8_t selector;
    PY25Q16_ReadBuffer(channel * RECORD_BYTES + SCAN_SELECTOR_OFFSET, &selector, 1);
    /* Stock 0..31 names a group, 32 selects all, and FF marks no selection. */
    return selector <= MR_CHANNELS_LIST ? selector + 1u : 0;
}

static void decode_tone(FREQ_Config_t *config, uint8_t type, uint32_t value)
{
    if (type == CODE_TYPE_CONTINUOUS_TONE && value <= UINT16_MAX) {
        uint8_t index = DCS_GetCtcssCode(value);
        if (index != UINT8_MAX && CTCSS_Options[index] == value) {
            config->CodeType = type;
            config->Code = index;
        }
    } else if ((type == CODE_TYPE_DIGITAL || type == CODE_TYPE_REVERSE_DIGITAL) && value <= 0x1ffu) {
        for (uint8_t index = 0; index < DCS_OPTION_COUNT; ++index) {
            if (DCS_GetOption(index) == value) {
                config->CodeType = type;
                config->Code = index;
                break;
            }
        }
    }
}

uint32_t K10_CHANNEL_OffsetFrequency(uint32_t frequency, uint32_t offset, unsigned direction)
{
    if (direction == TX_OFFSET_FREQUENCY_DIRECTION_ADD)
        return frequency >= MAX_FREQUENCY || offset > MAX_FREQUENCY - frequency ? MAX_FREQUENCY : frequency + offset;
    if (direction == TX_OFFSET_FREQUENCY_DIRECTION_SUB)
        return frequency <= MIN_FREQUENCY || offset > frequency - MIN_FREQUENCY ? MIN_FREQUENCY : frequency - offset;
    return frequency;
}

bool K10_CHANNEL_Read(uint16_t channel, unsigned side, ChannelScanDisplayInfo_t *info)
{
    static const STEP_Setting_t steps[] = {
        STEP_1kHz, STEP_1_5kHz, STEP_2kHz, STEP_2_5kHz, STEP_5kHz, STEP_6_25kHz,
        STEP_8_33kHz, STEP_9kHz, STEP_10kHz, STEP_12_5kHz, STEP_15kHz, STEP_20kHz, STEP_25kHz,
    };
    static const ModulationMode_t modes[] = {
        MODULATION_FM, MODULATION_AM, MODULATION_USB, MODULATION_USB,
    };
    if (side >= 2 || read_band(channel) >= BAND_N_ELEM)
        return false;

    uint32_t slot = channel;
    uint32_t base = 0;
    if (IS_FREQ_CHANNEL(channel)) {
        slot = 2u * (channel - FREQ_CHANNEL_FIRST) + side;
        base = VFO_BASE;
    }
    uint8_t raw[RECORD_BYTES];
    PY25Q16_ReadBuffer(base + slot * RECORD_BYTES, raw, sizeof(raw));
    const uint32_t frequency = decode_frequency(raw);
    if (!frequency)
        return false;

    *info = (ChannelScanDisplayInfo_t){0};
    info->rx.Frequency = frequency;
    info->offset = read_le32(raw + 4);
    if (info->offset > 99999999u)
        info->offset = 1000000u;
    info->txOffsetFrequencyDirection = raw[0x0c] <= TX_OFFSET_FREQUENCY_DIRECTION_SUB
                                           ? raw[0x0c] : TX_OFFSET_FREQUENCY_DIRECTION_OFF;
    if (FREQUENCY_GetBand(frequency) == BAND2_108MHz)
        info->txOffsetFrequencyDirection = TX_OFFSET_FREQUENCY_DIRECTION_OFF;
    info->tx.Frequency = K10_CHANNEL_OffsetFrequency(frequency, info->offset, info->txOffsetFrequencyDirection);
    info->stepSetting = raw[0x0e] < ARRAY_SIZE(steps) ? steps[raw[0x0e]] : STEP_25kHz;
    info->stepFrequency = gStepFrequencyTable[info->stepSetting];
    info->modulation = raw[0x15] < ARRAY_SIZE(modes) ? modes[raw[0x15]] : MODULATION_FM;
    info->frequencyReverse = raw[0x12] == 1;
    info->channelBandwidth = raw[0x0d] == 1 ? BANDWIDTH_NARROW : BANDWIDTH_WIDE;
    info->busyChannelLock = raw[0x11] == 1;
    info->txLock = true;
    info->outputPower = OUTPUT_POWER_LOW1;

    if (info->modulation == MODULATION_FM) {
        decode_tone(&info->rx, raw[0x0a], read_le32(raw + 0x28));
        decode_tone(&info->tx, raw[0x0b], read_le32(raw + 0x2c));
    }
    return true;
}

void K10_CHANNEL_ReadName(uint16_t channel, char *name)
{
    name[0] = '\0';
    if (!K10_CHANNEL_ReadFrequency(channel))
        return;

    uint8_t raw[NAME_BYTES];
    PY25Q16_ReadBuffer(channel * RECORD_BYTES + NAME_OFFSET, raw, sizeof(raw));
    K10_CHANNEL_DecodeName(raw, name, NAME_BYTES + 1u);
}

/* Both channel and group names expose ten GB2312 bytes in the stock UI. */
void K10_CHANNEL_DecodeName(const uint8_t *raw, char *name, unsigned size)
{
    if (size == 0)
        return;

    unsigned length = 0;
    for (unsigned i = 0; i < NAME_BYTES && length + 1u < size && raw[i] != 0 && raw[i] != UINT8_MAX; ++i) {
        if (raw[i] >= 0xa1 && raw[i] <= 0xf7 && i + 1u < NAME_BYTES &&
            raw[i + 1u] >= 0xa1 && raw[i + 1u] <= 0xfe)
            ++i;
        name[length++] = raw[i] >= 32 && raw[i] <= 126 ? raw[i] : '?';
    }
    while (length && name[length - 1u] == ' ')
        --length;
    name[length] = '\0';
}
