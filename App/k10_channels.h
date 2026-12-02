/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_CHANNELS_H
#define K10_CHANNELS_H

#include "misc.h"
#include "settings.h"

void K10_CHANNEL_InvalidateAttributes(void);
void K10_CHANNEL_ReadAttributes(uint16_t channel, ChannelAttributes_t *attributes);
void K10_CHANNEL_RestoreBookmarks(EEPROM_Config_t *settings);
uint32_t K10_CHANNEL_ReadFrequency(uint16_t channel);
bool K10_CHANNEL_Read(uint16_t channel, unsigned side, ChannelScanDisplayInfo_t *info);
void K10_CHANNEL_ReadName(uint16_t channel, char *name);
uint32_t K10_CHANNEL_OffsetFrequency(uint32_t frequency, uint32_t offset, unsigned direction);

#endif
