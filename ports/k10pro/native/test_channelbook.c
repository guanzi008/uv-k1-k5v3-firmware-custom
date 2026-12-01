/* SPDX-License-Identifier: Apache-2.0
 * Behavioral fixtures for the K10 native ChannelBook storage/UI boundary.
 * No target hardware or device data is required.
 */
#include "channelbook.h"
#include "channel_display.h"
#include "k10/frontpanel.h"
#include "k10/spi_nor.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static struct channel channels[CHANNEL_COUNT];
static uint8_t attributes[CHANNEL_COUNT];
static uint8_t lists[CHANNELBOOK_LISTS][128];
static uint16_t failing_channel;
static int failing_list;
static unsigned record_reads, list_reads, invalid_reads;
static uint32_t time_ms;
static uint8_t drawn_names[2][CHANNEL_NAME_BYTES + 1u];
static unsigned drawn_count;

bool channels_valid(uint16_t index, uint8_t bands)
{
    if (index >= CHANNEL_COUNT) { ++invalid_reads; return false; }
    return attributes[index] < 7u && (bands & (1u << attributes[index]));
}
bool channels_read(uint16_t index, struct channel *out)
{
    ++record_reads;
    if (index >= CHANNEL_COUNT) { ++invalid_reads; return false; }
    if (attributes[index] >= 7u || index == failing_channel) return false;
    *out = channels[index];
    return true;
}
void channels_decode_name(uint8_t *out, const uint8_t *data, unsigned bytes)
{
    /* Same public decoder contract as V7; fixtures include valid GB2312 and
     * erased names. The ChannelBook core never interprets a glyph's pixels. */
    unsigned i = 0;
    while (i < bytes && data[i] && data[i] != 0xffu) {
        uint8_t c = data[i];
        if (c >= 0xa1u && c <= 0xf7u && i + 1u < bytes &&
            data[i + 1u] >= 0xa1u && data[i + 1u] <= 0xfeu) {
            out[i++] = c;
            out[i] = data[i];
        } else out[i] = c >= 32u && c <= 126u ? c : '?';
        ++i;
    }
    out[i] = 0;
}
bool spi_nor_read(uint32_t address, void *out, size_t bytes)
{
    assert(address >= 0x16000u && address < 0x17000u);
    assert((address - 0x16000u) % 128u == 0 && bytes == 128u);
    unsigned list = (address - 0x16000u) / 128u;
    assert(list < CHANNELBOOK_LISTS);
    ++list_reads;
    if ((int)list == failing_list) {
        /* A failed transport may have overwritten half the caller's buffer. */
        memcpy(out, lists[list], bytes / 2u);
        return false;
    }
    memcpy(out, lists[list], bytes);
    return true;
}
void frontpanel_draw_text(uint8_t *fb, unsigned page, const char *text, bool inverted)
{
    (void)inverted;
    assert(page < 8u && strlen(text) < 26u);
    memcpy(fb + page * 128u, text, strlen(text));
}
void display_channel_name(uint8_t *fb, unsigned page, const uint8_t *name, uint32_t elapsed)
{
    (void)elapsed;
    assert(page == 2u || page == 5u);
    assert(strlen((const char *)name) <= CHANNEL_NAME_BYTES);
    assert(drawn_count < 2u);
    memcpy(drawn_names[drawn_count++], name, strlen((const char *)name) + 1u);
    /* Exercise the documented two-page footprint with framebuffer sentinels. */
    memset(fb + page * 128u, 0x3c, 256u);
}
char *format_frequency(char *out, uint32_t hz)
{
    int n = sprintf(out, "%u.%05u", hz / 1000000u, hz % 1000000u / 10u);
    return out + n;
}

static void reset_fixture(void)
{
    memset(channels, 0, sizeof channels);
    memset(attributes, 0xff, sizeof attributes);
    memset(lists, 0xff, sizeof lists);
    failing_channel = CHANNELBOOK_NONE;
    failing_list = -1;
    invalid_reads = record_reads = list_reads = 0;
    time_ms = 1;
}
static void add_channel(unsigned i, unsigned band, const char *name)
{
    assert(i < CHANNEL_COUNT && strlen(name) <= CHANNEL_NAME_BYTES);
    attributes[i] = (uint8_t)band;
    channels[i].hz = 145000000u + i * 10u;
    memcpy(channels[i].name, name, strlen(name) + 1u);
    /* Deliberately disagree with actual table membership. */
    channels[i].scan_list = i == 998u ? 0u : 32u;
}
static void list_name(unsigned i, const char *name)
{
    assert(i < CHANNELBOOK_LISTS && strlen(name) <= CHANNEL_NAME_BYTES);
    memset(lists[i], 0, CHANNEL_NAME_BYTES);
    memcpy(lists[i], name, strlen(name));
}
static void list_word(unsigned list, unsigned offset, uint16_t value)
{
    assert(list < CHANNELBOOK_LISTS && offset + 1u < 128u);
    lists[list][offset] = (uint8_t)value;
    lists[list][offset + 1u] = (uint8_t)(value >> 8);
}
static void member(unsigned list, unsigned slot, uint16_t value)
{
    assert(slot < 48u);
    list_word(list, 0x18u + 2u * slot, value);
}
static void poll(struct channelbook *s)
{
    record_reads = list_reads = 0;
    channelbook_poll(s, time_ms++);
    assert(record_reads <= 8u && list_reads <= 1u);
    assert(!(record_reads && list_reads));
    assert(!invalid_reads);
}
static void settle(struct channelbook *s)
{
    unsigned guard = 0;
    while (s->phase != CHANNELBOOK_READY || s->row_pending) {
        assert(++guard < 300u);
        poll(s);
    }
}
static void key(struct channelbook *s, unsigned value)
{
    record_reads = list_reads = 0;
    channelbook_key(s, (uint8_t)value);
    assert(!record_reads && !list_reads); /* Dispatch never blocks on NOR. */
}
static void enter_number(struct channelbook *s, unsigned value)
{
    key(s, value / 100u);
    key(s, value / 10u % 10u);
    key(s, value % 10u);
    key(s, 17);
}
static void draw(struct channelbook *s)
{
    uint8_t buffer[1026];
    memset(buffer, 0xa5, sizeof buffer);
    drawn_count = 0;
    record_reads = list_reads = 0;
    channelbook_draw(s, buffer + 1u, time_ms);
    assert(buffer[0] == 0xa5 && buffer[1025] == 0xa5);
    assert(!record_reads && !list_reads);
}
static void sparse_fixture(void)
{
    reset_fixture();
    add_channel(0, 0, "alpha");
    add_channel(99, 0, "bravo");
    add_channel(499, 0, "9TEST");
    add_channel(700, 0, "");
    add_channel(900, 0, "\xc9\xcf\xba\xa3\xce\xde\xcf\xdf\xb5\xe7\xd6\xd0\xbc\xcc\xcc\xa8");
    add_channel(998, 0, "Zulu");
    add_channel(500, 1, "DISABLED");
    add_channel(100, 0, "READFAIL");
    failing_channel = 100;
    list_name(0, "\xc9\xcf\xba\xa3\xce\xde\xcf\xdf\xb5\xe7\xd6\xd0\xbc\xcc\xcc\xa8");
    member(0, 0, 99); member(0, 1, 0); member(0, 2, 99);
    list_name(1, "EMPTY NAMED");
    list_name(31, "LAST LIST");
    member(31, 0, 998); member(31, 1, 900); member(31, 2, 998);
    member(31, 3, 999); member(31, 4, 500); member(31, 5, 100);
    /* Priority slots and trailing padding must not turn into members. */
    list_word(31, 0x10, 499); list_word(31, 0x12, 700);
    list_word(31, 0x78, 499);
}
static void test_sparse_lists_and_number(void)
{
    sparse_fixture();
    struct channelbook s;
    channelbook_open(&s, 998, 1);
    settle(&s);
    assert(s.total == 6 && s.ungrouped == 2 && s.union_complete);
    assert(s.list_count[0] == 2 && s.list_count[1] == 0 && s.list_count[31] == 2);
    assert(s.range_count[9] == 2 && s.read_error);
    key(&s, 13); settle(&s); /* List 1: full 16-byte Chinese name. */
    draw(&s);
    assert(drawn_count == 2 && strlen((const char *)drawn_names[0]) == 16);
    assert(!memcmp(drawn_names[0], lists[0], 16));
    key(&s, 13); key(&s, 13); settle(&s);
    assert(s.group == 32);
    key(&s, 17); settle(&s);
    assert(s.rows[0].id == 998 && s.rows[1].id == 900);
    key(&s, 13); settle(&s); draw(&s);
    assert(s.rows[0].id == 900 && s.rows[1].id == 998);
    assert(!memcmp(drawn_names[0], channels[900].name, 17));
    key(&s, 13); settle(&s);
    assert(s.selected == 998); /* Deduplicated membership: no extra 998 row. */
    assert(channelbook_take_selection(&s) == CHANNELBOOK_NONE);
    key(&s, 18); key(&s, 13); settle(&s); /* Ungrouped from actual list union. */
    assert(s.group == 33);
    key(&s, 17); settle(&s);
    assert(s.rows[0].id == 499 && s.rows[1].id == 700);
    enter_number(&s, 999); settle(&s);
    assert(s.selected == 998 && s.group == 0 && !channelbook_exit_requested(&s));
    assert(channelbook_take_selection(&s) == CHANNELBOOK_NONE);
    key(&s, 17);
    assert(channelbook_exit_requested(&s));
    assert(channelbook_take_selection(&s) == 998);
    assert(channelbook_take_selection(&s) == CHANNELBOOK_NONE);
}
static void test_catalogs_and_backspace(void)
{
    sparse_fixture();
    struct channelbook s;
    channelbook_open(&s, 998, 1); settle(&s);
    key(&s, 15); settle(&s); /* Number ranges. */
    assert(s.catalog == CHANNELBOOK_RANGE);
    key(&s, 12); settle(&s);
    assert(s.group == 9 && s.rows[0].count == 2);
    key(&s, 17); settle(&s);
    assert(s.selected == 998);
    key(&s, 15); settle(&s); /* Name groups from either view. */
    assert(s.catalog == CHANNELBOOK_NAME && s.group == 0);
    key(&s, 13); settle(&s);
    assert(s.group == 1 && s.rows[0].count == 2); /* lowercase a/b */
    key(&s, 17); settle(&s);
    assert(s.rows[0].id == 0 && s.rows[1].id == 99);
    key(&s, 18); key(&s, 13); key(&s, 13); settle(&s);
    assert(s.group == 9); /* GB2312 is not an ASCII initial. */
    key(&s, 17); settle(&s);
    assert(s.selected == 900);
    enter_number(&s, 0);
    assert(s.message == CHANNELBOOK_BAD_NUMBER && s.input_digits == 3);
    key(&s, 18); assert(s.input_digits == 2 && !s.exit_requested);
    key(&s, 14); key(&s, 14);
    assert(!s.input_digits);
    key(&s, 18); assert(s.view == CHANNELBOOK_DIRECTORY && !s.exit_requested);
    key(&s, 18); assert(s.exit_requested);
}
static void test_empty_and_failures(void)
{
    reset_fixture();
    struct channelbook s;
    channelbook_open(&s, CHANNELBOOK_NONE, 1); settle(&s);
    assert(!s.total && !s.ungrouped);
    key(&s, 17); settle(&s); draw(&s);
    assert(s.selected == CHANNELBOOK_NONE && drawn_count == 0);
    key(&s, 17);
    assert(channelbook_take_selection(&s) == CHANNELBOOK_NONE && !s.exit_requested);
    key(&s, 15); settle(&s); draw(&s);
    assert(s.catalog == CHANNELBOOK_RANGE && drawn_count == 0);
    sparse_fixture();
    failing_list = 31;
    channelbook_open(&s, 998, 1); settle(&s);
    assert(!s.union_complete && s.list_failed == 0x80000000u && !s.list_count[31]);
    assert(!s.ungrouped); /* Unknown membership must not claim UNGROUPED. */
    for (unsigned i = 0; i < 40; ++i) {
        key(&s, 13); assert(s.group != 33);
    }
    sparse_fixture();
    channelbook_open(&s, 998, 1); settle(&s);
    failing_channel = 998; /* Storage fails after indexing, before confirm. */
    key(&s, 17); settle(&s);
    assert(!s.rows[0].valid && s.message == CHANNELBOOK_READ_ERROR);
    key(&s, 17);
    assert(!s.exit_requested && channelbook_take_selection(&s) == CHANNELBOOK_NONE);
}
static void test_full_999_and_early_exit(void)
{
    reset_fixture();
    for (unsigned i = 0; i < CHANNEL_COUNT; ++i) add_channel(i, 0, "N");
    struct channelbook s;
    channelbook_open(&s, 998, 1); settle(&s);
    assert(s.total == 999 && s.ungrouped == 999 && s.range_count[9] == 99);
    key(&s, 17); settle(&s);
    key(&s, 13); settle(&s); assert(s.selected == 0);
    key(&s, 12); settle(&s); assert(s.selected == 998);
    key(&s, 9); key(&s, 9); key(&s, 9); key(&s, 9);
    assert(s.input_digits == 4 && s.input_value == 9999);
    key(&s, 17);
    assert(s.message == CHANNELBOOK_BAD_NUMBER && !s.exit_requested);
    key(&s, 14); key(&s, 17); settle(&s);
    assert(s.selected == 998 && !s.input_digits && !s.exit_requested);
    key(&s, 1); key(&s, 0); key(&s, 0); key(&s, 0); key(&s, 17);
    assert(s.message == CHANNELBOOK_BAD_NUMBER && s.selected == 998);
    draw(&s);
    channelbook_open(&s, 0, 1);
    poll(&s); key(&s, 18);
    assert(channelbook_exit_requested(&s));
    record_reads = list_reads = 0;
    channelbook_poll(&s, ++time_ms);
    assert(!record_reads && !list_reads);
}
int main(void)
{
    test_sparse_lists_and_number();
    test_catalogs_and_backspace();
    test_empty_and_failures();
    test_full_999_and_early_exit();
    printf("ChannelBook: 999-slot bounds, real 32-list dedup/union, sparse/empty/failed reads, "
           "GB2312/name/range directories, two-step selection, cooperative IO and framebuffer bounds passed; state=%zu bytes\n",
           sizeof(struct channelbook));
    return 0;
}
