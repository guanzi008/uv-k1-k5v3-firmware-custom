/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_channels.h"

#include <string.h>

#include "driver/py25q16.h"
#include "k10_cps.h"
#include "k10_memory.h"

enum {
    RECORD_BYTES = K10_CHANNEL_RECORD_BYTES,
    VFO_BASE = 0x10000,
    ATTRIBUTES_BASE = 0x11000,
    BOOKMARKS_BASE = 0x15000,
    BAND_POLICY = 0x19008,
    INLINE_BANDS = 0x19010,
    BAND_GROUPS = 0x1c000,
    BAND_GROUP_BYTES = 272,
    BAND_GROUP_COUNT = 8,
    BAND_GROUP_FLAGS = 16,
    ALL_BANDS = (1u << BAND_N_ELEM) - 1u,
    SCAN_SELECTOR_OFFSET = 0x16,
    NAME_OFFSET = 0x18,
    NAME_BYTES = 10,
    MIN_FREQUENCY = 2500000,
    MAX_FREQUENCY = 58000000,
};

static uint8_t attribute_block[64];
static uint16_t attribute_start = UINT16_MAX;
static uint8_t enabled_bands = ALL_BANDS;
static uint8_t scan_excluded[(MR_CHANNELS_MAX + 7u) / 8u];
static uint8_t weather_from_vfo, weather_pending;
static const STEP_Setting_t steps[] = {
    STEP_1kHz, STEP_1_5kHz, STEP_2kHz, STEP_2_5kHz, STEP_5kHz, STEP_6_25kHz,
    STEP_8_33kHz, STEP_9kHz, STEP_10kHz, STEP_12_5kHz, STEP_15kHz, STEP_20kHz, STEP_25kHz,
};

static uint16_t read_le16(const uint8_t *data)
{
    return data[0] | (uint16_t)data[1] << 8;
}

static uint32_t read_le32(const uint8_t *data)
{
    return read_le16(data) | (uint32_t)read_le16(data + 2) << 16;
}

static void write_le32(uint8_t *data, uint32_t word)
{
    for (unsigned i = 0; i < 4; ++i)
        data[i] = word >> (8u * i);
}

void K10_CHANNEL_InvalidateAttributes(void)
{
    attribute_start = UINT16_MAX;
}

static uint32_t band_group_address(unsigned selected)
{
    if (selected > BAND_GROUP_COUNT)
        return 0;
    uint32_t address = INLINE_BANDS;
    for (unsigned group = 1; group <= selected; ++group) {
        const uint32_t base = BAND_GROUPS + (group - 1u) * BAND_GROUP_BYTES;
        uint8_t header[4];
        PY25Q16_ReadBuffer(base, header, sizeof(header));
        if (read_le32(header) != 0x5a5a9876u)
            return 0;
        if (group == selected)
            address = base + BAND_GROUP_FLAGS;
    }
    return address;
}

#ifdef K10PRO_TX
bool K10_CHANNEL_TxLimits(uint32_t frequency, uint32_t *lower, uint32_t *upper)
{
    const unsigned band = K10_CHANNEL_StockBand(frequency);
    if (band >= BAND_N_ELEM)
        return false;

    uint8_t policy[3], permission;
    PY25Q16_ReadBuffer(BAND_POLICY, policy, sizeof(policy));
    if (policy[0] > 1 || policy[2] > 1)
        return false;
    const uint32_t table = band_group_address(policy[1]);
    if (!table)
        return false;
    PY25Q16_ReadBuffer(table + 8u + band, &permission, 1);
    if (permission != 1)
        return false;

    *lower = K10_StockBandLimits[band][0];
    *upper = K10_StockBandLimits[band][1];
    if (!policy[0])
        return true;
    uint8_t raw_lower[4], raw_upper[4];
    PY25Q16_ReadBuffer(table + 80u + 4u * band, raw_lower, sizeof(raw_lower));
    PY25Q16_ReadBuffer(table + 112u + 4u * band, raw_upper, sizeof(raw_upper));
    const uint32_t first = read_le32(raw_lower), last = read_le32(raw_upper);
    return first >= *lower && last <= *upper && first < last &&
           frequency >= first && frequency <= last;
}

unsigned K10_CHANNEL_MaxPower(void)
{
    uint8_t model;
    PY25Q16_ReadBuffer(0x1b000u, &model, 1);
    return model == 1 ? 2 : 1;
}

unsigned K10_CHANNEL_PowerLevel(uint8_t setting)
{
    return setting == OUTPUT_POWER_HIGH ? K10_CHANNEL_MaxPower() : setting == OUTPUT_POWER_MID ? 1 : 0;
}

uint8_t K10_CHANNEL_PowerSetting(unsigned level)
{
    static const uint8_t settings[] = {OUTPUT_POWER_LOW1, OUTPUT_POWER_MID, OUTPUT_POWER_HIGH};
    return settings[level < ARRAY_SIZE(settings) ? level : 1];
}
#endif

void K10_CHANNEL_LoadBandPolicy(void)
{
    uint8_t policy[2];
    PY25Q16_ReadBuffer(BAND_POLICY, policy, sizeof(policy));
    enabled_bands = ALL_BANDS;
    if (policy[0] != 1)
        return;

    const uint32_t flags_address = band_group_address(policy[1]);
    uint8_t flags[BAND_N_ELEM];
    uint8_t mask = 0;
    PY25Q16_ReadBuffer(flags_address ? flags_address : INLINE_BANDS, flags, sizeof(flags));
    for (unsigned band = 0; band < BAND_N_ELEM; ++band)
        if (flags[band] != 0)
            mask |= 1u << band;

    /* The stock firmware retains its 400 MHz band if every flag is zero. */
    enabled_bands = mask ? mask : (1u << BAND6_400MHz);
}

bool K10_CHANNEL_BandEnabled(unsigned band)
{
    return band < BAND_N_ELEM && (enabled_bands & (1u << band)) != 0;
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
    const uint8_t attribute_band = attribute_block[channel - start] & 0x0f;
    const unsigned band = IS_FREQ_CHANNEL(channel) ? channel - FREQ_CHANNEL_FIRST : attribute_band;
    return attribute_band < BAND_N_ELEM && K10_CHANNEL_BandEnabled(band) ? band : UINT8_MAX;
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
    uint8_t bookmarks[16], general[13], force_memory;
    PY25Q16_ReadBuffer(BOOKMARKS_BASE, bookmarks, sizeof(bookmarks));
    PY25Q16_ReadBuffer(0x13000u, general, sizeof(general));
    PY25Q16_ReadBuffer(0x1900au, &force_memory, 1);
    settings->VFO_OPEN = general[8] != 0;
    const bool memory_only = !settings->VFO_OPEN || force_memory == 1;
    settings->TX_VFO = general[12] == 0 ? general[0] == 1 : general[12] == 2;
    settings->RX_VFO = settings->TX_VFO;
    for (unsigned side = 0; side < 2; ++side) {
        const uint8_t *data = bookmarks + side * 2u;
        uint16_t current = read_le16(data);
        const uint16_t vfo = read_le16(data + 4);
        const uint16_t memory = read_le16(data + 8);
        const uint16_t weather = read_le16(data + 12);
        settings->NoaaChannel[side] = IS_NOAA_CHANNEL(weather) ? weather : NOAA_CHANNEL_FIRST;
        if (memory_only)
            current = memory < MR_CHANNELS_MAX ? memory : MR_CHANNEL_FIRST;
        if (IS_FREQ_CHANNEL(vfo))
            settings->FreqChannel[side] = vfo;
        if (memory < MR_CHANNELS_MAX)
            settings->MrChannel[side] = memory;
        if (IS_FREQ_CHANNEL(current))
            settings->FreqChannel[side] = current;
        settings->ScreenChannel[side] = current < MR_CHANNELS_MAX || IS_NOAA_CHANNEL(current)
                                       ? current : settings->FreqChannel[side];
    }
}

void K10_CHANNEL_SetWeatherSelection(unsigned side, uint16_t channel)
{
    gEeprom.ScreenChannel[side] = channel;
    if (IS_NOAA_CHANNEL(channel))
        gEeprom.NoaaChannel[side] = channel;
    else if (channel < MR_CHANNELS_MAX)
        gEeprom.MrChannel[side] = channel;
    weather_pending |= 1u << side;
}

bool K10_CHANNEL_ToggleWeather(unsigned side)
{
    uint8_t force_memory;
    PY25Q16_ReadBuffer(0x1900au, &force_memory, 1);
    if (force_memory == 1)
        return false;
    const uint16_t current = gEeprom.ScreenChannel[side];
    const unsigned bit = 1u << side;
    if (!IS_NOAA_CHANNEL(current)) {
        weather_from_vfo &= ~bit;
        if (IS_FREQ_CHANNEL(current))
            weather_from_vfo |= bit;
        K10_CHANNEL_SetWeatherSelection(side, gEeprom.NoaaChannel[side]);
    } else {
        uint16_t channel = gEeprom.FreqChannel[side];
        if (!(weather_from_vfo & bit)) {
            const uint16_t memory = RADIO_FindNextChannel(gEeprom.MrChannel[side], RADIO_CHANNEL_UP, false, side);
            if (memory < MR_CHANNELS_MAX)
                channel = memory;
        }
        K10_CHANNEL_SetWeatherSelection(side, channel);
    }
    return true;
}

bool K10_CHANNEL_SaveWeatherBookmarks(const EEPROM_Config_t *settings)
{
    if (!weather_pending)
        return true;
    uint16_t bookmarks[8];
    PY25Q16_ReadBuffer(BOOKMARKS_BASE, (uint8_t *)bookmarks, sizeof bookmarks);
    for (unsigned side = 0; side < 2; ++side) {
        if (!(weather_pending & (1u << side)))
            continue;
        const uint16_t current = settings->ScreenChannel[side];
        bookmarks[side] = current;
        const unsigned slot = IS_NOAA_CHANNEL(current) ? 6u : IS_FREQ_CHANNEL(current) ? 2u : 4u;
        bookmarks[side + slot] = current;
    }
    weather_pending = 0;
    return K10_MEMORY_WriteConfig(BOOKMARKS_BASE, (const uint8_t *)bookmarks, sizeof bookmarks);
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

uint32_t K10_CHANNEL_StockTone(uint8_t type, uint32_t value)
{
    if ((type == CODE_TYPE_CONTINUOUS_TONE && value >= 600u && value <= 2600u) ||
        ((type == CODE_TYPE_DIGITAL || type == CODE_TYPE_REVERSE_DIGITAL) && value <= 0x1ffu) ||
        (type == K10_TONE_RAW23 && value <= 0x7fffffu) ||
        (type == K10_TONE_RAW24 && value <= 0xffffffu))
        return (uint32_t)type << 24 | value;
    return 0;
}

static void decode_tone(FREQ_Config_t *config, uint8_t type, uint32_t value)
{
    const uint32_t tone = K10_CHANNEL_StockTone(type, value);
    if (!tone)
        return;
    if (type == CODE_TYPE_CONTINUOUS_TONE) {
        uint8_t index = DCS_GetCtcssCode(value);
        if (index != UINT8_MAX && CTCSS_Options[index] == value) {
            config->CodeType = type;
            config->Code = index;
            return;
        }
    } else if (type == CODE_TYPE_DIGITAL || type == CODE_TYPE_REVERSE_DIGITAL) {
        for (uint8_t index = 0; index < DCS_OPTION_COUNT; ++index) {
            if (DCS_GetOption(index) == value) {
                config->CodeType = type;
                config->Code = index;
                return;
            }
        }
    }
    /* Preserve valid codes outside the F4HWN menus in the stock representation. */
    config->StockTone = tone;
}

uint32_t K10_CHANNEL_Tone(const FREQ_Config_t *config)
{
    if (config->StockTone)
        return config->StockTone;
    const uint32_t type = config->CodeType;
    if (type == CODE_TYPE_CONTINUOUS_TONE && config->Code < ARRAY_SIZE(CTCSS_Options))
        return type << 24 | CTCSS_Options[config->Code];
    if ((type == CODE_TYPE_DIGITAL || type == CODE_TYPE_REVERSE_DIGITAL) && config->Code < DCS_OPTION_COUNT)
        return type << 24 | DCS_GetOption(config->Code);
    return 0;
}

uint32_t K10_CHANNEL_OffsetFrequency(uint32_t frequency, uint32_t offset, unsigned direction)
{
    if (direction == TX_OFFSET_FREQUENCY_DIRECTION_ADD)
        return frequency >= MAX_FREQUENCY || offset > MAX_FREQUENCY - frequency ? MAX_FREQUENCY : frequency + offset;
    if (direction == TX_OFFSET_FREQUENCY_DIRECTION_SUB)
        return frequency <= MIN_FREQUENCY || offset > frequency - MIN_FREQUENCY ? MIN_FREQUENCY : frequency - offset;
    return frequency;
}

static uint32_t record_address(uint16_t channel, unsigned side)
{
    if (IS_FREQ_CHANNEL(channel))
        return VFO_BASE + (2u * (channel - FREQ_CHANNEL_FIRST) + side) * RECORD_BYTES;
    return channel * RECORD_BYTES;
}

bool K10_CHANNEL_ReadRecord(uint16_t channel, unsigned side, uint8_t *raw)
{
    if (side >= 2 || read_band(channel) >= BAND_N_ELEM)
        return false;
    PY25Q16_ReadBuffer(record_address(channel, side), raw, RECORD_BYTES);
    return decode_frequency(raw) != 0;
}

bool K10_CHANNEL_Read(uint16_t channel, unsigned side, ChannelScanDisplayInfo_t *info)
{
    static const ModulationMode_t modes[] = {
        MODULATION_FM, MODULATION_AM, MODULATION_USB, MODULATION_CW,
    };
    uint8_t raw[RECORD_BYTES];
    if (!K10_CHANNEL_ReadRecord(channel, side, raw))
        return false;

    const uint32_t frequency = read_le32(raw);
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
    info->squelchLevel = raw[0x17] <= 9 ? raw[0x17] : 4;
    info->stockSignaling = (raw[0x13] == 1 ? K10_SIGNAL_CHANNEL : 0) |
                           (raw[0x3c] == 1 ? K10_SIGNAL_FIVE : 0) |
                           (raw[0x3d] == 1 ? K10_SIGNAL_APRS : 0);
    info->txLock = true;
#ifdef K10PRO_TX
    const unsigned level = raw[0x10] <= K10_CHANNEL_MaxPower() ? raw[0x10] : 1;
    info->outputPower = K10_CHANNEL_PowerSetting(level);
    info->dtmfPttIdTxMode = raw[0x14] <= PTT_ID_BOTH ? raw[0x14] : PTT_ID_OFF;
#else
    info->outputPower = OUTPUT_POWER_LOW1;
#endif

    if (info->modulation == MODULATION_FM) {
        decode_tone(&info->rx, raw[0x0a], read_le32(raw + 0x28));
        decode_tone(&info->tx, raw[0x0b], read_le32(raw + 0x2c));
    }
    return true;
}

bool K10_CHANNEL_SaveInfo(uint16_t channel, const VFO_Info_t *vfo)
{
    if (channel >= MR_CHANNELS_MAX || !K10_CPS_AccessAllowed())
        return false;
    uint8_t record[RECORD_BYTES];
    PY25Q16_ReadBuffer(channel * RECORD_BYTES, record, sizeof(record));
    write_le32(record, vfo->freq_config_RX.Frequency);
    write_le32(record + 4, vfo->TX_OFFSET_FREQUENCY);
    const uint32_t rx = K10_CHANNEL_Tone(&vfo->freq_config_RX), tx = K10_CHANNEL_Tone(&vfo->freq_config_TX);
    record[0x0a] = rx >> 24;
    record[0x0b] = tx >> 24;
    write_le32(record + 0x28, rx & 0xffffffu);
    write_le32(record + 0x2c, tx & 0xffffffu);
    record[0x0c] = vfo->TX_OFFSET_FREQUENCY_DIRECTION;
    record[0x0d] = vfo->CHANNEL_BANDWIDTH == BANDWIDTH_NARROW;
    record[0x0e] = ARRAY_SIZE(steps) - 1u;
    for (uint8_t i = 0; i < ARRAY_SIZE(steps); ++i)
        if (vfo->STEP_SETTING == steps[i]) {
            record[0x0e] = i;
            break;
        }
    record[0x11] = vfo->BUSY_CHANNEL_LOCK != 0;
    record[0x13] = (vfo->StockSignaling & K10_SIGNAL_CHANNEL) != 0;
    record[0x3c] = (vfo->StockSignaling & K10_SIGNAL_FIVE) != 0;
    record[0x3d] = (vfo->StockSignaling & K10_SIGNAL_APRS) != 0;
#ifdef K10PRO_TX
    record[0x10] = K10_CHANNEL_PowerLevel(vfo->OUTPUT_POWER);
    record[0x14] = vfo->DTMF_PTT_ID_TX_MODE <= PTT_ID_BOTH ? vfo->DTMF_PTT_ID_TX_MODE : PTT_ID_OFF;
#endif
    record[0x12] = vfo->FrequencyReverse;
    record[0x15] = vfo->Modulation <= MODULATION_CW ? vfo->Modulation : MODULATION_FM;
    record[0x16] = vfo->SCANLIST_PARTICIPATION > 0 &&
                   vfo->SCANLIST_PARTICIPATION <= SCAN_LIST_MODE_ALL ? vfo->SCANLIST_PARTICIPATION - 1 : 0xff;
    record[0x17] = vfo->SquelchLevel;
    if (!K10_MEMORY_WriteChannel(channel, record))
        return false;
    MR_InvalidateChannelAttributesCache();
    return true;
}

bool K10_CHANNEL_SaveAprsRx(uint16_t channel, unsigned side, bool enabled)
{
    uint8_t record[RECORD_BYTES];
    return K10_CHANNEL_ReadRecord(channel, side, record) &&
           (record[0x3d] == (uint8_t)enabled ||
            (K10_CPS_AccessAllowed() && K10_MEMORY_WriteAprsRx(record_address(channel, side) + 0x3du, enabled)));
}

bool K10_CHANNEL_Rename(uint16_t channel, const char *name)
{
    if (!K10_CHANNEL_ReadFrequency(channel) || !K10_CPS_AccessAllowed())
        return false;
    uint8_t record[RECORD_BYTES];
    PY25Q16_ReadBuffer(channel * RECORD_BYTES, record, sizeof(record));
    memset(record + NAME_OFFSET, 0, 16);
    for (unsigned i = 0; i < NAME_BYTES && name[i]; ++i)
        record[NAME_OFFSET + i] = name[i];
    return K10_MEMORY_WriteChannel(channel, record);
}

bool K10_CHANNEL_Delete(uint16_t channel)
{
    const uint8_t deleted = UINT8_MAX;
    if (channel >= MR_CHANNELS_MAX || !K10_CPS_AccessAllowed() ||
        !K10_MEMORY_DeleteBlock(ATTRIBUTES_BASE + channel, &deleted, 1, false))
        return false;
    MR_InvalidateChannelAttributesCache();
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
