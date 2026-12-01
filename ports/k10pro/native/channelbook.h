/* Copyright 2026 Armel F4HWN and K10 Pro port contributors.
 * Native adaptation of the F4HWN ChannelBook directory/selection workflow.
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef K10_NATIVE_CHANNELBOOK_H
#define K10_NATIVE_CHANNELBOOK_H
#include <stdbool.h>
#include <stdint.h>
#include "channels.h"

#define CHANNELBOOK_BITS ((CHANNEL_COUNT + 7u) / 8u)
#define CHANNELBOOK_LISTS 32u
#define CHANNELBOOK_RANGES 10u
#define CHANNELBOOK_ALPHA 11u
#define CHANNELBOOK_NONE UINT16_MAX

enum channelbook_catalog { CHANNELBOOK_SCAN, CHANNELBOOK_RANGE, CHANNELBOOK_NAME };
enum channelbook_view { CHANNELBOOK_DIRECTORY, CHANNELBOOK_CHANNELS };
enum channelbook_phase {
    CHANNELBOOK_INDEX_CHANNELS, CHANNELBOOK_INDEX_LISTS, CHANNELBOOK_READY,
    CHANNELBOOK_LOAD_LIST, CHANNELBOOK_FILTER_NAMES
};
enum channelbook_message {
    CHANNELBOOK_MESSAGE_NONE, CHANNELBOOK_BAD_NUMBER, CHANNELBOOK_UNAVAILABLE,
    CHANNELBOOK_READ_ERROR
};

struct channelbook_row {
    uint32_t hz;
    uint16_t id, count;
    uint8_t name[CHANNEL_NAME_BYTES + 1u];
    bool valid;
};

/* All mutable state belongs to the receiver acquisition union. No global BSS.
 * Indexes cache bits/counts, never 999 full records. Poll reads at most eight
 * channel records OR one 128-byte scan-list record per invocation.
 * Directory group IDs: scan 0=ALL, 1..32=lists, 33=UNGROUPED;
 * range 0..9=001..100 through 901..999; name 0..10 (last=unnamed).
 */
struct channelbook {
    uint8_t valid_bits[CHANNELBOOK_BITS];
    uint8_t grouped_bits[CHANNELBOOK_BITS];
    uint8_t member_bits[CHANNELBOOK_BITS];
    uint16_t list_count[CHANNELBOOK_LISTS];
    uint16_t range_count[CHANNELBOOK_RANGES];
    uint16_t alpha_count[CHANNELBOOK_ALPHA];
    struct channelbook_row rows[2];
    uint32_t list_named, list_failed, changed_ms, refresh_ms;
    uint16_t total, ungrouped, progress, current, selected, pending_selection;
    uint16_t input_value;
    uint8_t bands, catalog, view, phase, group, scan_progress, input_digits;
    uint8_t row_pending, message;
    bool dirty, exit_requested, read_error, union_complete;
};

void channelbook_open(struct channelbook *book, uint16_t current, uint8_t bands);
void channelbook_poll(struct channelbook *book, uint32_t now);
void channelbook_key(struct channelbook *book, uint8_t key);
void channelbook_draw(struct channelbook *book, uint8_t *fb, uint32_t now);
uint16_t channelbook_take_selection(struct channelbook *book);
bool channelbook_exit_requested(const struct channelbook *book);

#endif
