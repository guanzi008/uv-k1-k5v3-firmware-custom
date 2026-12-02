/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_font.h"

#include <string.h>

#include "driver/py25q16.h"
#include "driver/st7565.h"
#include "font.h"
#include "k10_channels.h"
#include "ui/helper.h"

enum {
    NAME_BYTES = 10,
    GLYPH_BYTES = 32,
    GB2312_BASE = 0x56c00,
    LAYOUT_ANCHOR = 0x96a22,
};

struct glyph_layout {
    uint8_t offset, columns, shift;
};

static struct glyph_layout layout(void)
{
    static const uint8_t factory[] = {0xc0, 0x7c, 0x54, 0xd6, 0x54, 0x7c, 0xc0, 0x48};
    static const uint8_t v6[] = {0x80, 0xf0, 0x98, 0xf0, 0x80, 0x80, 0xd0, 0xb0};
    uint8_t bytes[sizeof(factory)];
    PY25Q16_ReadBuffer(LAYOUT_ANCHOR, bytes, sizeof(bytes));
    if (!memcmp(bytes, v6, sizeof(bytes)))
        return (struct glyph_layout){2, 12, 1};
    if (!memcmp(bytes, factory, sizeof(bytes)))
        return (struct glyph_layout){2, 13, 0};
    return (struct glyph_layout){0, 16, 0};
}

static bool is_pair(const uint8_t *name, unsigned i, unsigned length)
{
    return i + 1u < length && name[i] >= 0xa1 && name[i] <= 0xf7 &&
           name[i + 1u] >= 0xa1 && name[i + 1u] <= 0xfe;
}

static unsigned read_column(const uint8_t *glyph, unsigned column, struct glyph_layout shape)
{
    const unsigned offset = shape.offset + column;
    return (glyph[offset] | (unsigned)glyph[offset + 16u] << 8) >> shape.shift;
}

static void draw_ascii(uint8_t letter, unsigned x, unsigned page, bool tall)
{
    char text[2] = {letter >= ' ' && letter <= '~' ? letter : '?', 0};
    if (tall)
        UI_PrintString(text, x, 0, page, 8);
    else
        UI_PrintStringSmallNormal(text, x, 0, page);
}

static void draw_glyph(const uint8_t *gb, unsigned x, unsigned page, bool tall, struct glyph_layout shape)
{
    const unsigned slot = (gb[0] - 0xa1u) * 94u + gb[1] - 0xa1u;
    uint8_t glyph[GLYPH_BYTES];
    PY25Q16_ReadBuffer(GB2312_BASE + GLYPH_BYTES * slot, glyph, sizeof(glyph));
    bool erased = true;
    for (unsigned i = 0; i < sizeof(glyph); ++i)
        erased &= glyph[i] == UINT8_MAX;
    if (erased) {
        draw_ascii('?', x, page, tall && shape.columns >= 8);
        return;
    }

    if (tall) {
        for (unsigned col = 0; col < shape.columns; ++col) {
            const unsigned pixels = read_column(glyph, col, shape);
            gFrameBuffer[page][x + col] = pixels;
            gFrameBuffer[page + 1u][x + col] = pixels >> 8;
        }
    } else {
        for (unsigned col = 0; col < shape.columns; col += 2u) {
            unsigned pixels = read_column(glyph, col, shape);
            if (col + 1u < shape.columns)
                pixels |= read_column(glyph, col + 1u, shape);
            unsigned compact = 0;
            for (unsigned row = 0; row < 8; ++row)
                if ((pixels >> (2u * row)) & 3u)
                    compact |= 1u << row;
            gFrameBuffer[page][x + col / 2u] = compact;
        }
    }
}

static bool draw_text(const uint8_t *name, unsigned capacity, unsigned start, unsigned end,
                      unsigned page, bool tall, bool require_chinese)
{
    const bool centered = end != 0;
    if (!end || end > LCD_WIDTH)
        end = LCD_WIDTH;
    if (start >= end || page >= FRAME_LINES - (tall ? 1u : 0u))
        return false;

    bool chinese = false;
    unsigned length = 0;
    for (; length < capacity && name[length] && name[length] != UINT8_MAX; ++length)
        if (is_pair(name, length, capacity)) {
            chinese = true;
            ++length;
        }
    if (require_chinese && !chinese)
        return false;

    const struct glyph_layout shape = chinese ? layout() : (struct glyph_layout){0};
    const unsigned ascii_width = tall ? 8u : FONT_SMALL_WIDTH + 1u;
    const unsigned glyph_width = (tall ? shape.columns : (shape.columns + 1u) / 2u) + 1u;
    unsigned i = 0, width = 0;
    while (i < length) {
        const bool pair = is_pair(name, i, length);
        const unsigned columns = pair ? glyph_width : ascii_width;
        if (width + columns > end - start)
            break;
        width += columns;
        i += pair ? 2u : 1u;
    }
    if (!i)
        return false;

    if (centered)
        start += (end - start - width) / 2u;
    for (unsigned index = 0; index < i;) {
        if (is_pair(name, index, length)) {
            draw_glyph(name + index, start, page, tall, shape);
            start += glyph_width;
            index += 2;
        } else {
            draw_ascii(name[index++], start, page, tall);
            start += ascii_width;
        }
    }
    return true;
}

static bool draw_name(uint32_t address, unsigned start, unsigned end, unsigned page, bool tall)
{
    uint8_t name[NAME_BYTES];
    PY25Q16_ReadBuffer(address, name, sizeof(name));
    return draw_text(name, sizeof(name), start, end, page, tall, true);
}

void K10_FONT_DrawText(const char *text, unsigned length, unsigned start, unsigned end,
                       unsigned page, bool tall)
{
    draw_text((const uint8_t *)text, length, start, end, page, tall, false);
}

bool K10_FONT_ChannelName(uint16_t channel, unsigned start, unsigned end, unsigned page, bool tall)
{
    return channel < MR_CHANNELS_MAX && draw_name(channel * 64u + 0x18u, start, end, page, tall);
}

bool K10_FONT_GroupName(unsigned group, unsigned start, unsigned end, unsigned page, bool tall)
{
    return group >= 1 && group <= MR_CHANNELS_LIST &&
           draw_name(0x16000u + (group - 1u) * 128u, start, end, page, tall);
}
