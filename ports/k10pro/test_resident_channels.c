/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_channels.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t snapshot[0x1c880];
static unsigned reads;

void PY25Q16_ReadBuffer(uint32_t address, void *buffer, uint32_t size)
{
    assert(address <= sizeof(snapshot) && size <= sizeof(snapshot) - address);
    memcpy(buffer, snapshot + address, size);
    ++reads;
}

static void put16(uint8_t *bytes, uint16_t value)
{
    bytes[0] = value;
    bytes[1] = value >> 8;
}

static void put32(uint8_t *bytes, uint32_t value)
{
    put16(bytes, value);
    put16(bytes + 2, value >> 16);
}

static uint32_t get32(const uint8_t *bytes)
{
    return bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static void synthetic(void)
{
    uint8_t *last = snapshot + 998 * 64;
    memset(snapshot, 0xff, sizeof(snapshot));
    memset(last, 0, 64);
    put32(last, 14552500);
    put32(last + 4, 60000);
    last[0x0a] = CODE_TYPE_CONTINUOUS_TONE;
    last[0x0b] = CODE_TYPE_REVERSE_DIGITAL;
    last[0x0c] = TX_OFFSET_FREQUENCY_DIRECTION_ADD;
    last[0x0d] = 1;
    last[0x12] = 1;
    memcpy(last + 0x18, "X\xc4\xe3" "AB   ", 8);
    put32(last + 0x28, 885);
    put32(last + 0x2c, 023);
    snapshot[0x11000 + 998] = 0xa2;

    ChannelAttributes_t attributes;
    K10_CHANNEL_ReadAttributes(998, &attributes);
    assert(attributes.band == 2 && attributes.scanlist == 1 && !attributes.exclude);
    K10_CHANNEL_ReadAttributes(997, &attributes);
    assert(attributes.__val == UINT16_MAX && reads == 2);
    K10_CHANNEL_ReadAttributes(FREQ_CHANNEL_LAST + 1, &attributes);
    assert(attributes.__val == UINT16_MAX && reads == 2);

    last[0x16] = 31;
    assert(K10_CHANNEL_ReadScanSelector(998) == 32);
    last[0x16] = 32;
    assert(K10_CHANNEL_ReadScanSelector(998) == SCAN_LIST_MODE_ALL);
    last[0x16] = 0xff;
    assert(K10_CHANNEL_ReadScanSelector(998) == 0);
    K10_CHANNEL_SetScanExcluded(998, true);
    K10_CHANNEL_InvalidateAttributes();
    K10_CHANNEL_ReadAttributes(998, &attributes);
    assert(attributes.exclude);
    K10_CHANNEL_ResetScanExclusions();

    ChannelScanDisplayInfo_t info;
    assert(!K10_CHANNEL_Read(997, 0, &info));
    assert(K10_CHANNEL_Read(998, 0, &info));
    assert(info.rx.Frequency == 14552500 && info.tx.Frequency == 14612500);
    assert(info.frequencyReverse && info.txLock && info.channelBandwidth == BANDWIDTH_NARROW);
    assert(info.rx.CodeType == CODE_TYPE_CONTINUOUS_TONE && CTCSS_Options[info.rx.Code] == 885);
    assert(info.tx.CodeType == CODE_TYPE_REVERSE_DIGITAL && DCS_GetOption(info.tx.Code) == 023);

    const uint16_t steps[] = {100, 150, 200, 250, 500, 625, 833, 900, 1000, 1250, 1500, 2000, 2500};
    for (unsigned i = 0; i < 256; ++i) {
        last[0x0e] = i;
        assert(K10_CHANNEL_Read(998, 0, &info));
        assert(info.stepFrequency == (i < ARRAY_SIZE(steps) ? steps[i] : 2500));
        assert(FREQUENCY_GetStepIdxFromSortedIdx(FREQUENCY_GetSortedIdxFromStepIdx(info.stepSetting)) == info.stepSetting);
    }
    assert(K10_CHANNEL_ReadFrequency(998) == 14552500);
    assert(!K10_CHANNEL_ReadFrequency(FREQ_CHANNEL_FIRST));
    char name[11];
    K10_CHANNEL_ReadName(998, name);
    assert(!strcmp(name, "X?AB"));

    last[0x15] = 1;
    assert(K10_CHANNEL_Read(998, 0, &info));
    assert(info.modulation == MODULATION_AM && !info.rx.CodeType && !info.tx.CodeType);
    put32(last + 4, UINT32_MAX);
    assert(K10_CHANNEL_Read(998, 0, &info) && info.offset == 1000000);
    assert(K10_CHANNEL_OffsetFrequency(2500001, 2, TX_OFFSET_FREQUENCY_DIRECTION_SUB) == 2500000);
    assert(K10_CHANNEL_OffsetFrequency(57999999, 2, TX_OFFSET_FREQUENCY_DIRECTION_ADD) == 58000000);

    put32(last, UINT32_MAX);
    assert(!K10_CHANNEL_Read(998, 0, &info) && !K10_CHANNEL_ReadFrequency(998));
    K10_CHANNEL_ReadName(998, name);
    assert(!*name);

    const unsigned band = BAND6_400MHz;
    const uint16_t vfo = FREQ_CHANNEL_FIRST + band;
    snapshot[0x11000 + vfo] = band;
    K10_CHANNEL_InvalidateAttributes();
    put32(snapshot + 0x10000 + (2 * band) * 64, 43312500);
    put32(snapshot + 0x10000 + (2 * band + 1) * 64, 43317500);
    assert(K10_CHANNEL_Read(vfo, 0, &info) && info.rx.Frequency == 43312500);
    assert(K10_CHANNEL_Read(vfo, 1, &info) && info.rx.Frequency == 43317500);
    assert(!K10_CHANNEL_Read(vfo, 2, &info));

    put16(snapshot + 0x15000, 998);
    put16(snapshot + 0x15002, vfo);
    put16(snapshot + 0x15004, vfo);
    put16(snapshot + 0x1500a, 97);
    EEPROM_Config_t settings = {.FreqChannel = {FREQ_CHANNEL_FIRST, FREQ_CHANNEL_FIRST}};
    K10_CHANNEL_RestoreBookmarks(&settings);
    assert(settings.ScreenChannel[0] == 998 && settings.FreqChannel[0] == vfo);
    assert(settings.ScreenChannel[1] == vfo && settings.FreqChannel[1] == vfo);
    assert(settings.MrChannel[1] == 97);
}

static void band_policy(void)
{
    const uint32_t control = 0x19008;
    const uint32_t inline_flags = 0x19010;
    const uint32_t group1 = 0x1c000;
    const uint32_t group2 = group1 + 272;
    memset(snapshot, 0xff, sizeof(snapshot));
    memset(snapshot + inline_flags, 0, 7);
    snapshot[inline_flags + BAND3_137MHz] = 1;
    put32(snapshot + group2, 0x5a5a9876);
    memset(snapshot + group2 + 16, 0, 7);
    snapshot[group2 + 16 + BAND7_470MHz] = 1;

    snapshot[control + 1] = 2;
    K10_CHANNEL_LoadBandPolicy();
    assert(K10_CHANNEL_BandEnabled(BAND3_137MHz) && K10_CHANNEL_BandEnabled(BAND7_470MHz));

    snapshot[control] = 1;
    K10_CHANNEL_LoadBandPolicy();
    assert(K10_CHANNEL_BandEnabled(BAND3_137MHz) && !K10_CHANNEL_BandEnabled(BAND7_470MHz));

    put32(snapshot + group1, 0x5a5a9876);
    K10_CHANNEL_LoadBandPolicy();
    assert(!K10_CHANNEL_BandEnabled(BAND3_137MHz) && K10_CHANNEL_BandEnabled(BAND7_470MHz));

    snapshot[control + 1] = 9;
    memset(snapshot + inline_flags, 0, 7);
    K10_CHANNEL_LoadBandPolicy();
    for (unsigned band = 0; band <= BAND_N_ELEM; ++band)
        assert(K10_CHANNEL_BandEnabled(band) == (band == BAND6_400MHz));
}

static void archived_nor(const char *path)
{
    FILE *input = fopen(path, "rb");
    assert(input != NULL);
    assert(fread(snapshot, 1, sizeof(snapshot), input) == sizeof(snapshot));
    assert(fclose(input) == 0);
    K10_CHANNEL_LoadBandPolicy();
    K10_CHANNEL_InvalidateAttributes();

    unsigned memories = 0, vfos = 0;
    ChannelScanDisplayInfo_t info;
    for (unsigned channel = 0; channel < MR_CHANNELS_MAX; ++channel) {
        uint32_t frequency = get32(snapshot + channel * 64);
        bool present = K10_CHANNEL_BandEnabled(snapshot[0x11000 + channel] & 15u)
                       && frequency >= 2500000 && frequency <= 58000000;
        assert(K10_CHANNEL_Read(channel, 0, &info) == present);
        assert(K10_CHANNEL_ReadFrequency(channel) == (present ? frequency : 0));
        if (present) {
            assert(info.rx.Frequency == frequency && info.txLock);
            ++memories;
        }
    }
    for (unsigned band = 0; band < BAND_N_ELEM; ++band) {
        for (unsigned side = 0; side < 2; ++side) {
            uint32_t frequency = get32(snapshot + 0x10000 + (2 * band + side) * 64);
            uint16_t channel = FREQ_CHANNEL_FIRST + band;
            bool present = K10_CHANNEL_BandEnabled(band) && (snapshot[0x11000 + channel] & 15u) < 7u
                           && frequency >= 2500000 && frequency <= 58000000;
            assert(K10_CHANNEL_Read(channel, side, &info) == present);
            if (present) {
                assert(info.rx.Frequency == frequency && info.txLock);
                ++vfos;
            }
        }
    }
    printf("Archived NOR record comparison: %u/%u populated memory slots and %u/14 VFO records\n",
           memories, MR_CHANNELS_MAX, vfos);
}

int main(int argc, char **argv)
{
    assert(argc == 1 || argc == 2);
    synthetic();
    band_policy();
    puts("Resident channels: mapping, names, offsets, tones, bookmarks, erased records, and band policy passed");
    if (argc == 2)
        archived_nor(argv[1]);
    return 0;
}
