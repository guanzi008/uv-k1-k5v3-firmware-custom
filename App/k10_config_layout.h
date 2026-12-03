/* SPDX-License-Identifier: MIT */
#ifndef K10_CONFIG_LAYOUT_H
#define K10_CONFIG_LAYOUT_H

#include <stdbool.h>
#include <stdint.h>

enum K10_ConfigGroup {
    CPS_VFO, CPS_RADIO, CPS_GENERAL, CPS_BOOKMARKS, CPS_SCAN, CPS_CONTACTS, CPS_APRS,
    CPS_MESSAGES, CPS_DEVICE_NAME, CPS_PICTURE, CPS_NO_GROUP,
};

enum K10_ConfigGroup K10_CONFIG_PcGroup(uint32_t address, unsigned count);
enum K10_ConfigGroup K10_CONFIG_PhoneGroup(uint32_t address, unsigned count);
bool K10_CONFIG_Valid(enum K10_ConfigGroup group, uint32_t address, const uint8_t *data,
                      const uint8_t *old, unsigned count);
bool K10_CONFIG_BroadcastFrequency(unsigned group, uint32_t frequency);

#endif
