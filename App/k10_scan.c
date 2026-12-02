/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_scan.h"

#include <string.h>

#include "driver/py25q16.h"
#include "k10_channels.h"

enum {
    GROUPS_BASE = 0x16000,
    GROUP_BYTES = 128,
    GROUP_NAME_BYTES = 10,
    PRIORITY_OFFSET = 0x10,
    MEMBERS_OFFSET = 0x18,
    MEMBERS_PER_GROUP = 48,
    HOME_PRIORITY = 0x5a5a,
};

static uint8_t group_data[MEMBERS_OFFSET - PRIORITY_OFFSET + 2 * MEMBERS_PER_GROUP];
static uint8_t cached_group;
static uint8_t mix_members[(MR_CHANNELS_MAX + 7u) / 8u];
static uint32_t cached_mix_mask;

static struct {
    uint16_t home;
    uint8_t group;
    uint8_t next_slot;
    uint8_t priority_slot;
    int8_t direction;
    bool priorities_enabled;
} scan;

static uint16_t read_word(const uint8_t *data)
{
    return data[0] | (uint16_t)data[1] << 8;
}

static uint32_t group_address(uint8_t group)
{
    return GROUPS_BASE + (group - 1u) * GROUP_BYTES;
}

static bool load_group(uint8_t group)
{
    if (!group || group > MR_CHANNELS_LIST)
        return false;
    if (cached_group != group) {
        PY25Q16_ReadBuffer(group_address(group) + PRIORITY_OFFSET, group_data, sizeof(group_data));
        cached_group = group;
    }
    return true;
}

static uint16_t group_member(unsigned slot)
{
    return read_word(group_data + MEMBERS_OFFSET - PRIORITY_OFFSET + 2 * slot);
}

static bool group_contains(uint16_t channel)
{
    for (unsigned slot = 0; slot < MEMBERS_PER_GROUP; ++slot)
        if (group_member(slot) == channel)
            return true;
    return false;
}

static void load_mix(void)
{
    const uint32_t mask = gEeprom.SCAN_LIST_MIX_MASK;
    if (cached_mix_mask == mask)
        return;

    memset(mix_members, 0, sizeof(mix_members));
    for (uint8_t group = 1; group <= MR_CHANNELS_LIST; ++group) {
        if (!(mask & (UINT32_C(1) << (group - 1u))))
            continue;
        load_group(group);
        for (unsigned slot = 0; slot < MEMBERS_PER_GROUP; ++slot) {
            uint16_t channel = group_member(slot);
            if (channel < MR_CHANNELS_MAX)
                mix_members[channel / 8u] |= 1u << (channel % 8u);
        }
    }
    cached_mix_mask = mask;
}

void K10_SCAN_Init(void)
{
    cached_group = 0;
    cached_mix_mask = 0;
    memset(mix_members, 0, sizeof(mix_members));
    K10_SCAN_Reset(MR_CHANNELS_MAX);
    for (uint8_t group = 1; group <= MR_CHANNELS_LIST; ++group) {
        uint8_t name[GROUP_NAME_BYTES];
        PY25Q16_ReadBuffer(group_address(group), name, sizeof(name));
        K10_CHANNEL_DecodeName(name, gListName[group - 1u], sizeof(gListName[0]));
    }
}

void K10_SCAN_Reset(uint16_t home)
{
    scan.home = home;
    scan.group = 0;
    gEeprom.SCANLIST_PRIORITY_CH[0] = MR_CHANNELS_MAX;
    gEeprom.SCANLIST_PRIORITY_CH[1] = MR_CHANNELS_MAX;
}

bool K10_SCAN_Contains(uint8_t list, uint16_t channel)
{
    if (channel >= MR_CHANNELS_MAX)
        return false;
    if (list == SCAN_LIST_MODE_ALL)
        return true;
    if (list == SCAN_LIST_MODE_MIX) {
        load_mix();
        return (mix_members[channel / 8u] >> (channel % 8u)) & 1u;
    }
    return load_group(list) && group_contains(channel);
}

static bool usable_channel(uint16_t channel)
{
    return RADIO_CheckValidChannel(channel, true, SCAN_LIST_MODE_ALL);
}

bool K10_SCAN_HasMembers(uint8_t list)
{
    if (list == SCAN_LIST_MODE_ALL)
        return true;
    if (list == SCAN_LIST_MODE_MIX)
        return RADIO_FindNextChannel(0, SCAN_FWD, true, list) != UINT16_MAX;
    if (load_group(list)) {
        for (unsigned slot = 0; slot < MEMBERS_PER_GROUP; ++slot)
            if (usable_channel(group_member(slot)))
                return true;
    }
    return false;
}

static uint8_t advance_slot(uint8_t slot, int8_t direction)
{
    if (direction < 0)
        return slot == 0 ? MEMBERS_PER_GROUP - 1 : slot - 1;
    return slot == MEMBERS_PER_GROUP - 1 ? 0 : slot + 1;
}

static uint16_t resolve_priority(uint16_t stored)
{
    if (stored == HOME_PRIORITY)
        return RADIO_CheckValidChannel(scan.home, false, 0) ? scan.home : MR_CHANNELS_MAX;
    if (RADIO_CheckValidChannel(stored, false, 0) && group_contains(stored))
        return stored;
    return MR_CHANNELS_MAX;
}

static void select_group(uint8_t group, uint16_t current, int8_t direction)
{
    scan.group = group;
    scan.direction = direction;
    scan.priorities_enabled = gEeprom.SCAN_LIST_ENABLED;
    scan.priority_slot = 0;
    scan.next_slot = direction < 0 ? MEMBERS_PER_GROUP - 1 : 0;
    for (unsigned slot = 0; slot < MEMBERS_PER_GROUP; ++slot) {
        const uint8_t index = scan.next_slot;
        scan.next_slot = advance_slot(index, direction);
        if (group_member(index) == current)
            break;
    }

    const uint16_t p1 = read_word(group_data);
    const uint16_t p2 = read_word(group_data + 2);
    gEeprom.SCANLIST_PRIORITY_CH[0] = scan.priorities_enabled ? resolve_priority(p1) : MR_CHANNELS_MAX;
    gEeprom.SCANLIST_PRIORITY_CH[1] = scan.priorities_enabled && p1 != p2 ? resolve_priority(p2) : MR_CHANNELS_MAX;
}

uint16_t K10_SCAN_Next(uint16_t current, int8_t direction)
{
    const uint8_t list = gEeprom.SCAN_LIST_DEFAULT;
    if (list == SCAN_LIST_MODE_ALL || list == SCAN_LIST_MODE_MIX) {
        K10_SCAN_Reset(scan.home);
        return RADIO_FindNextChannel(current + direction, direction, true, list);
    }
    if (!load_group(list))
        return UINT16_MAX;
    if (list != scan.group || direction != scan.direction || scan.priorities_enabled != gEeprom.SCAN_LIST_ENABLED)
        select_group(list, current, direction);

    /* Each pass visits the two enabled priorities and one ordinary slot. */
    for (unsigned pass = 0; pass < 2; ++pass) {
        while (scan.priority_slot < 2) {
            const uint16_t channel = gEeprom.SCANLIST_PRIORITY_CH[scan.priority_slot++];
            if (usable_channel(channel))
                return channel;
        }
        scan.priority_slot = 0;
        for (unsigned slot = 0; slot < MEMBERS_PER_GROUP; ++slot) {
            const uint16_t channel = group_member(scan.next_slot);
            scan.next_slot = advance_slot(scan.next_slot, direction);
            if (channel != gEeprom.SCANLIST_PRIORITY_CH[0] && channel != gEeprom.SCANLIST_PRIORITY_CH[1] &&
                usable_channel(channel))
                return channel;
        }
        /* With only priority members, start their next pass immediately. */
    }
    return UINT16_MAX;
}
