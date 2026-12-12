/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_CHANNELS_H
#define K10_CHANNELS_H

#include "k10_bands.h"
#include "misc.h"
#include "settings.h"

enum {
    K10_TONE_RAW23 = 4,
    K10_TONE_RAW24 = 5,
    K10_CHANNEL_RECORD_BYTES = 64,
    K10_SIGNAL_CHANNEL = 1u << 0,
    K10_SIGNAL_FIVE = 1u << 1,
    K10_SIGNAL_APRS = 1u << 2,
};

uint32_t K10_CHANNEL_Tone(const FREQ_Config_t *config);
uint32_t K10_CHANNEL_StockTone(uint8_t type, uint32_t value);
bool K10_CHANNEL_ReadRecord(uint16_t channel, unsigned side, uint8_t *raw);
#ifdef K10PRO_TX
bool K10_CHANNEL_TxLimits(uint32_t frequency, uint32_t *lower, uint32_t *upper);
unsigned K10_CHANNEL_MaxPower(void);
unsigned K10_CHANNEL_PowerLevel(uint8_t setting);
uint8_t K10_CHANNEL_PowerSetting(unsigned level);
#endif
bool K10_CHANNEL_SaveInfo(uint16_t channel, const VFO_Info_t *vfo);
bool K10_CHANNEL_SaveAprsRx(uint16_t channel, unsigned side, bool enabled);
bool K10_CHANNEL_Rename(uint16_t channel, const char *name);
bool K10_CHANNEL_Delete(uint16_t channel);
void K10_CHANNEL_InvalidateAttributes(void);
void K10_CHANNEL_LoadBandPolicy(void);
bool K10_CHANNEL_BandEnabled(unsigned band);
void K10_CHANNEL_ResetScanExclusions(void);
void K10_CHANNEL_SetScanExcluded(uint16_t channel, bool excluded);
void K10_CHANNEL_ReadAttributes(uint16_t channel, ChannelAttributes_t *attributes);
void K10_CHANNEL_RestoreBookmarks(EEPROM_Config_t *settings);
bool K10_CHANNEL_ToggleWeather(unsigned side);
void K10_CHANNEL_SetWeatherSelection(unsigned side, uint16_t channel);
bool K10_CHANNEL_SaveWeatherBookmarks(const EEPROM_Config_t *settings);
uint32_t K10_CHANNEL_ReadFrequency(uint16_t channel);
uint8_t K10_CHANNEL_ReadScanSelector(uint16_t channel);
bool K10_CHANNEL_Read(uint16_t channel, unsigned side, ChannelScanDisplayInfo_t *info);
void K10_CHANNEL_ReadName(uint16_t channel, char *name);
void K10_CHANNEL_DecodeName(const uint8_t *raw, char *name, unsigned size);
uint32_t K10_CHANNEL_OffsetFrequency(uint32_t frequency, uint32_t offset, unsigned direction);

#endif
