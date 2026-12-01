/* Copyright 2026 Armel F4HWN and K10 Pro port contributors.
 * Derived from App/apps/channelbook/channelbook_app.c (directory navigation,
 * number-entry and deferred selection workflow), Apache-2.0.
 * Modified for K10's 999 records, real 32 scan-list tables, 16-byte GB2312
 * names and cooperative native receiver service. No legacy overlay ABI,
 * settings-bank addresses, resource writes or blocking app loop are used.
 * SPDX-License-Identifier: Apache-2.0
 */
#include "channelbook.h"
#include "channel_display.h"
#include "k10/frontpanel.h"
#include "k10/spi_nor.h"
#include <string.h>

#define SCAN_BASE 0x16000u
#define SCAN_BYTES 128u
#define SCAN_MEMBERS 48u
#define GROUP_UNLISTED (CHANNELBOOK_LISTS + 1u)
#define KEY_UP 12u
#define KEY_DOWN 13u
#define KEY_STAR 14u
#define KEY_HASH 15u
#define KEY_MENU 17u
#define KEY_EXIT 18u
#define RECORD_BUDGET 8u

_Static_assert(CHANNEL_COUNT == 999u && CHANNEL_NAME_BYTES == 16u,
               "review ChannelBook for changed K10 storage");
_Static_assert(sizeof(struct channelbook) <= 1024u, "ChannelBook state budget");

static bool bit(const uint8_t *bits, unsigned i)
{
    return i < CHANNEL_COUNT && (bits[i >> 3] & (1u << (i & 7u)));
}
static void set_bit(uint8_t *bits, unsigned i)
{
    if (i < CHANNEL_COUNT) bits[i >> 3] |= (uint8_t)(1u << (i & 7u));
}
static uint16_t count_bits(const uint8_t *bits)
{
    uint16_t n = 0;
    for (unsigned i = 0; i < CHANNEL_COUNT; ++i) n += bit(bits, i);
    return n;
}
static uint16_t next_member(const uint8_t *bits, uint16_t from, bool forward)
{
    unsigned i = from < CHANNEL_COUNT ? from : (forward ? CHANNEL_COUNT - 1u : 0u);
    for (unsigned n = 0; n < CHANNEL_COUNT; ++n) {
        i = forward ? (i + 1u == CHANNEL_COUNT ? 0u : i + 1u) :
                      (i ? i - 1u : CHANNEL_COUNT - 1u);
        if (bit(bits, i)) return (uint16_t)i;
    }
    return CHANNELBOOK_NONE;
}
static unsigned alpha_group(const uint8_t *name)
{
    unsigned c = name[0];
    if (!c) return 10;
    if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    if (c < 'A' || c > 'Z') return c < 128u ? 0u : 9u;
    if (c <= 'O') return 1u + (c - 'A') / 3u;
    if (c <= 'S') return 6;
    if (c <= 'V') return 7;
    return 8;
}
static unsigned group_limit(const struct channelbook *s)
{
    return s->catalog == CHANNELBOOK_SCAN ? GROUP_UNLISTED + 1u :
           s->catalog == CHANNELBOOK_RANGE ? CHANNELBOOK_RANGES : CHANNELBOOK_ALPHA;
}
static uint16_t group_count(const struct channelbook *s, unsigned group)
{
    if (s->catalog == CHANNELBOOK_RANGE)
        return group < CHANNELBOOK_RANGES ? s->range_count[group] : 0;
    if (s->catalog == CHANNELBOOK_NAME)
        return group < CHANNELBOOK_ALPHA ? s->alpha_count[group] : 0;
    if (!group) return s->total;
    if (group == GROUP_UNLISTED) return s->union_complete ? s->ungrouped : 0;
    return group <= CHANNELBOOK_LISTS ? s->list_count[group - 1u] : 0;
}
static bool visible_group(const struct channelbook *s, unsigned group)
{
    if (group >= group_limit(s)) return false;
    if (s->catalog == CHANNELBOOK_SCAN) {
        if (!group) return true;
        if (group <= CHANNELBOOK_LISTS && (s->list_named & (1u << (group - 1u))))
            return true;
    }
    return group_count(s, group) != 0;
}
static uint8_t next_group(const struct channelbook *s, unsigned from, bool forward)
{
    unsigned limit = group_limit(s), i = from < limit ? from : limit - 1u;
    for (unsigned n = 0; n < limit; ++n) {
        i = forward ? (i + 1u) % limit : (i ? i - 1u : limit - 1u);
        if (visible_group(s, i)) return (uint8_t)i;
    }
    return 0;
}
static void queue_rows(struct channelbook *s)
{
    memset(s->rows, 0, sizeof s->rows);
    s->row_pending = 3;
    s->changed_ms = 0;
    s->dirty = true;
}
static void ready_group(struct channelbook *s)
{
    s->phase = CHANNELBOOK_READY;
    s->selected = bit(s->member_bits, s->current) ? s->current :
                  next_member(s->member_bits, CHANNELBOOK_NONE, true);
    queue_rows(s);
}
static void begin_group(struct channelbook *s)
{
    s->view = CHANNELBOOK_CHANNELS;
    s->message = CHANNELBOOK_MESSAGE_NONE;
    memset(s->member_bits, 0, sizeof s->member_bits);
    if (s->catalog == CHANNELBOOK_SCAN && s->group > 0 && s->group <= CHANNELBOOK_LISTS) {
        s->phase = CHANNELBOOK_LOAD_LIST;
    } else if (s->catalog == CHANNELBOOK_NAME) {
        s->progress = 0;
        s->phase = CHANNELBOOK_FILTER_NAMES;
    } else {
        for (unsigned i = 0; i < CHANNEL_COUNT; ++i) {
            bool include = s->catalog == CHANNELBOOK_RANGE ? i / 100u == s->group :
                           !s->group || (s->union_complete && !bit(s->grouped_bits, i));
            if (include && bit(s->valid_bits, i)) set_bit(s->member_bits, i);
        }
        ready_group(s);
    }
    s->dirty = true;
}
static void list_members(struct channelbook *s, const uint8_t raw[SCAN_BYTES])
{
    memset(s->member_bits, 0, sizeof s->member_bits);
    /* +0x00: 16-byte name; +0x10: four priority/reserved halfwords;
     * +0x18: 48 zero-based members. Priority fields are not extra members. */
    for (unsigned n = 0; n < SCAN_MEMBERS; ++n) {
        unsigned p = 0x18u + 2u * n;
        unsigned i = raw[p] | (unsigned)raw[p + 1u] << 8;
        if (bit(s->valid_bits, i)) set_bit(s->member_bits, i);
    }
}
static bool read_list(unsigned index, uint8_t raw[SCAN_BYTES])
{
    return index < CHANNELBOOK_LISTS && spi_nor_read(SCAN_BASE + index * SCAN_BYTES, raw, SCAN_BYTES);
}
static void plain_name(uint8_t *out, const char *name)
{
    unsigned i = 0;
    while (i < CHANNEL_NAME_BYTES && name[i]) { out[i] = (uint8_t)name[i]; ++i; }
    out[i] = 0;
}
static void load_row(struct channelbook *s, unsigned row)
{
    struct channelbook_row *r = &s->rows[row];
    r->valid = false;
    if (s->view == CHANNELBOOK_CHANNELS) {
        uint16_t i = row ? next_member(s->member_bits, s->selected, true) : s->selected;
        if (i == CHANNELBOOK_NONE || (row && i == s->selected)) return;
        struct channel ch;
        r->id = i;
        if (!channels_valid(i, s->bands) || !channels_read(i, &ch)) {
            s->read_error = true;
            s->message = CHANNELBOOK_READ_ERROR;
            return;
        }
        r->hz = ch.hz;
        memcpy(r->name, ch.name, sizeof r->name);
        r->name[CHANNEL_NAME_BYTES] = 0;
    } else {
        unsigned group = row ? next_group(s, s->group, true) : s->group;
        if (!visible_group(s, group) || (row && group == s->group)) return;
        r->id = (uint16_t)group;
        r->count = group_count(s, group);
        if (s->catalog == CHANNELBOOK_SCAN && group > 0 && group <= CHANNELBOOK_LISTS) {
            uint8_t raw[SCAN_BYTES];
            if (!read_list(group - 1u, raw)) {
                s->read_error = true;
                s->message = CHANNELBOOK_READ_ERROR;
                return;
            }
            channels_decode_name(r->name, raw, CHANNEL_NAME_BYTES);
            if (!r->name[0]) plain_name(r->name, "UNNAMED LIST");
        } else if (s->catalog == CHANNELBOOK_NAME) {
            static const char *const labels[CHANNELBOOK_ALPHA] = {
                "0-9 / SYMBOLS", "ABC", "DEF", "GHI", "JKL", "MNO",
                "PQRS", "TUV", "WXYZ", "CHINESE / OTHER", "NO NAME"
            };
            plain_name(r->name, labels[group]);
        } else {
            plain_name(r->name, s->catalog == CHANNELBOOK_RANGE ? "MEMORY RANGE" :
                       group ? "UNGROUPED" : "ALL CHANNELS");
        }
    }
    r->valid = true;
}

void channelbook_open(struct channelbook *s, uint16_t current, uint8_t bands)
{
    if (!s) return;
    memset(s, 0, sizeof *s);
    s->bands = bands;
    s->current = current;
    s->selected = s->pending_selection = CHANNELBOOK_NONE;
    s->union_complete = true;
    s->dirty = true;
}

void channelbook_poll(struct channelbook *s, uint32_t now)
{
    if (!s || s->exit_requested) return;
    if (!s->changed_ms) s->changed_ms = now;
    if (s->phase == CHANNELBOOK_INDEX_CHANNELS || s->phase == CHANNELBOOK_FILTER_NAMES) {
        bool initial = s->phase == CHANNELBOOK_INDEX_CHANNELS;
        for (unsigned n = 0; n < RECORD_BUDGET && s->progress < CHANNEL_COUNT; ++n) {
            unsigned i = s->progress++;
            if (initial ? !channels_valid((uint16_t)i, s->bands) : !bit(s->valid_bits, i)) continue;
            struct channel ch;
            if (!channels_read((uint16_t)i, &ch)) {
                s->read_error = true;
                continue;
            }
            unsigned alpha = alpha_group(ch.name);
            if (initial) {
                set_bit(s->valid_bits, i);
                ++s->total;
                ++s->range_count[i / 100u];
                ++s->alpha_count[alpha];
            } else if (alpha == s->group) {
                set_bit(s->member_bits, i);
            }
        }
        if (s->progress == CHANNEL_COUNT) {
            if (initial) s->phase = CHANNELBOOK_INDEX_LISTS;
            else ready_group(s);
        }
        s->dirty = true;
        return;
    }
    if (s->phase == CHANNELBOOK_INDEX_LISTS || s->phase == CHANNELBOOK_LOAD_LIST) {
        bool initial = s->phase == CHANNELBOOK_INDEX_LISTS;
        unsigned i = initial ? s->scan_progress : s->group - 1u;
        uint8_t raw[SCAN_BYTES];
        if (!read_list(i, raw)) {
            memset(s->member_bits, 0, sizeof s->member_bits);
            s->read_error = true;
            s->message = CHANNELBOOK_READ_ERROR;
            if (initial) {
                s->list_failed |= 1u << i;
                s->union_complete = false;
            }
        } else {
            list_members(s, raw);
            if (initial) {
                uint8_t name[CHANNEL_NAME_BYTES + 1u];
                channels_decode_name(name, raw, CHANNEL_NAME_BYTES);
                for (unsigned n = 0; name[n]; ++n)
                    if (name[n] != ' ') { s->list_named |= 1u << i; break; }
                s->list_count[i] = count_bits(s->member_bits);
                for (unsigned n = 0; n < CHANNELBOOK_BITS; ++n)
                    s->grouped_bits[n] |= s->member_bits[n];
            }
        }
        if (!initial) ready_group(s);
        else if (++s->scan_progress == CHANNELBOOK_LISTS) {
            s->ungrouped = s->union_complete ? s->total - count_bits(s->grouped_bits) : 0;
            s->phase = CHANNELBOOK_READY;
            queue_rows(s);
        }
        s->dirty = true;
        return;
    }
    if (s->row_pending) {
        unsigned row = s->row_pending & 1u ? 0u : 1u;
        load_row(s, row);
        s->row_pending &= (uint8_t)~(1u << row);
        s->dirty = true;
    }
    if (now - s->refresh_ms >= 450u) {
        s->refresh_ms = now;
        s->dirty = true;
    }
}

void channelbook_key(struct channelbook *s, uint8_t key)
{
    if (!s || s->exit_requested) return;
    if (key == KEY_EXIT || key == KEY_STAR) {
        if (s->input_digits) {
            --s->input_digits;
            s->input_value /= 10u;
            s->message = CHANNELBOOK_MESSAGE_NONE;
        } else if (key == KEY_EXIT) {
            if (s->view == CHANNELBOOK_CHANNELS) {
                s->view = CHANNELBOOK_DIRECTORY;
                s->phase = CHANNELBOOK_READY;
                s->message = CHANNELBOOK_MESSAGE_NONE;
                queue_rows(s);
            } else s->exit_requested = true;
        }
        s->dirty = true;
        return;
    }
    if (s->phase == CHANNELBOOK_INDEX_CHANNELS || s->phase == CHANNELBOOK_INDEX_LISTS) return;
    if (key == KEY_HASH) {
        s->catalog = (uint8_t)((s->catalog + 1u) % 3u);
        s->view = CHANNELBOOK_DIRECTORY;
        s->phase = CHANNELBOOK_READY;
        s->group = next_group(s, group_limit(s) - 1u, true);
        s->input_value = s->input_digits = 0;
        s->message = CHANNELBOOK_MESSAGE_NONE;
        queue_rows(s);
        return;
    }
    if (s->phase != CHANNELBOOK_READY) return;
    if (key <= 9u) {
        /* Keep one excess digit so CH1000 is rejected, not silently changed
         * into CH100. Backspace then restores the entered three-digit value. */
        if (s->input_digits < 4u) {
            s->input_value = (uint16_t)(10u * s->input_value + key);
            ++s->input_digits;
            s->message = CHANNELBOOK_MESSAGE_NONE;
        }
    } else if (key == KEY_MENU && s->input_digits) {
        if (s->input_digits > 3u || !s->input_value || !bit(s->valid_bits, s->input_value - 1u)) {
            s->message = CHANNELBOOK_BAD_NUMBER;
        } else {
            s->catalog = CHANNELBOOK_SCAN;
            s->group = 0;
            s->view = CHANNELBOOK_CHANNELS;
            s->selected = s->input_value - 1u;
            memcpy(s->member_bits, s->valid_bits, sizeof s->member_bits);
            s->input_value = s->input_digits = 0;
            s->message = CHANNELBOOK_MESSAGE_NONE;
            queue_rows(s);
        }
    } else if (s->input_digits) {
        return;
    } else if (key == KEY_MENU) {
        if (s->view == CHANNELBOOK_DIRECTORY) begin_group(s);
        else if (bit(s->member_bits, s->selected) && s->rows[0].valid &&
                 s->rows[0].id == s->selected) {
            s->pending_selection = s->selected;
            s->exit_requested = true;
        } else s->message = CHANNELBOOK_UNAVAILABLE;
    } else if (key == KEY_UP || key == KEY_DOWN) {
        if (s->view == CHANNELBOOK_DIRECTORY)
            s->group = next_group(s, s->group, key == KEY_DOWN);
        else s->selected = next_member(s->member_bits, s->selected, key == KEY_DOWN);
        s->message = CHANNELBOOK_MESSAGE_NONE;
        queue_rows(s);
    } else return;
    s->dirty = true;
}

static char *append(char *p, const char *s)
{
    while (*s) *p++ = *s++;
    *p = 0;
    return p;
}
void channelbook_draw(struct channelbook *s, uint8_t *fb, uint32_t now)
{
    if (!s || !fb) return;
    memset(fb, 0, 1024u);
    const char *title = s->catalog == CHANNELBOOK_SCAN ? "CHANNELBOOK SCAN" :
                        s->catalog == CHANNELBOOK_RANGE ? "CHANNELBOOK NUMBER" : "CHANNELBOOK NAME";
    frontpanel_draw_text(fb, 0, title, true);
    if (s->phase != CHANNELBOOK_READY) {
        char text[28], *p = append(text, s->phase == CHANNELBOOK_INDEX_LISTS ? "LISTS " : "CHANNELS ");
        format_decimal(p, s->phase == CHANNELBOOK_INDEX_LISTS ? s->scan_progress : s->progress);
        frontpanel_draw_text(fb, 2, "INDEXING / LOADING", false);
        frontpanel_draw_text(fb, 4, text, false);
        frontpanel_draw_text(fb, 7, "EXIT BACK", false);
        return;
    }
    for (unsigned row = 0; row < 2u; ++row) {
        const struct channelbook_row *r = &s->rows[row];
        if (!r->valid) continue;
        char text[32], *p = text;
        *p++ = row ? ' ' : '>';
        if (s->view == CHANNELBOOK_CHANNELS) {
            p = append(p, "CH");
            p = format_number(p, r->id + 1u, 3);
            *p++ = ' ';
            format_frequency(p, r->hz);
        } else {
            if (s->catalog == CHANNELBOOK_RANGE) {
                p = format_number(p, r->id * 100u + 1u, 3);
                *p++ = '-';
                unsigned end = (r->id + 1u) * 100u;
                p = format_number(p, end < CHANNEL_COUNT ? end : CHANNEL_COUNT, 3);
            } else if (s->catalog == CHANNELBOOK_SCAN && r->id && r->id <= CHANNELBOOK_LISTS) {
                p = append(p, "LIST ");
                p = format_number(p, r->id, 2);
            } else p = append(p, "GROUP");
            *p++ = ' ';
            p = format_decimal(p, r->count);
            append(p, " CH");
        }
        unsigned page = 1u + 3u * row;
        frontpanel_draw_text(fb, page, text, false);
        display_channel_name(fb, page + 1u, r->name, now - s->changed_ms);
    }
    if (!s->row_pending && !s->rows[0].valid && !s->rows[1].valid)
        frontpanel_draw_text(fb, 3, s->message == CHANNELBOOK_READ_ERROR ? "READ FAILED" : "NO CHANNELS", false);
    char input[26];
    const char *footer = "UP/DN MENU # EXIT";
    if (s->message == CHANNELBOOK_BAD_NUMBER) footer = "NO SUCH CHANNEL";
    else if (s->message == CHANNELBOOK_UNAVAILABLE) footer = "NOT AVAILABLE";
    else if (s->message == CHANNELBOOK_READ_ERROR) footer = "READ ERROR / EXIT";
    else if (s->input_digits) {
        char *p = append(input, "CH-");
        p = format_number(p, s->input_value, s->input_digits);
        append(p, " MENU FIND");
        footer = input;
    } else if (s->read_error) footer = "PARTIAL READ / EXIT";
    frontpanel_draw_text(fb, 7, footer, false);
}

uint16_t channelbook_take_selection(struct channelbook *s)
{
    if (!s) return CHANNELBOOK_NONE;
    uint16_t selected = s->pending_selection;
    s->pending_selection = CHANNELBOOK_NONE;
    return selected;
}
bool channelbook_exit_requested(const struct channelbook *s)
{
    return s && s->exit_requested;
}
