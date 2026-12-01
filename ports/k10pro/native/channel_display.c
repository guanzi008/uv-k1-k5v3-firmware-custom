/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 UV-K10 Pro firmware contributors.
 * Based on V7 src/channel_display.c; bounded glyph parsing and read fallback.
 */
#include "channel_display.h"
#include "k10/frontpanel.h"
#include "k10/spi_nor.h"
#include <string.h>

#define LCD_WIDTH 128u
#define SMALL_ASCII_BASE 0x56300u
#define GB2312_BASE 0x56c00u

static bool gb_pair(const uint8_t *p)
{
    return p[0] >= 0xa1u && p[0] <= 0xf7u &&
           p[1] >= 0xa1u && p[1] <= 0xfeu;
}
static unsigned glyph_bytes(const uint8_t *p)
{
    return gb_pair(p) ? 2u : 1u;
}
struct font_layout { uint8_t first_column, columns, shift; };
static struct font_layout identify_font(void)
{
    static const uint8_t v6[] = {0x80,0xf0,0x98,0xf0,0x80,0x80,0xd0,0xb0};
    static const uint8_t factory[] = {0xc0,0x7c,0x54,0xd6,0x54,0x7c,0xc0,0x48};
    uint8_t anchor[sizeof v6];
    /* V6 is preferred, but the installed resource determines layout. */
    if (spi_nor_read(0x96a22u, anchor, sizeof anchor)) {
        if (!memcmp(anchor, v6, sizeof anchor))
            return (struct font_layout){2,12,1};
        if (!memcmp(anchor, factory, sizeof anchor))
            return (struct font_layout){2,13,0};
    }
    return (struct font_layout){0,16,0};
}
static unsigned glyph_width(const uint8_t *p, struct font_layout layout)
{
    return gb_pair(p) ? layout.columns + 1u : 6u;
}
static const uint8_t *visible_start(const uint8_t *name, uint32_t elapsed, struct font_layout layout)
{
    unsigned width = 0, hidden = 0;
    for (const uint8_t *p = name; *p; p += glyph_bytes(p))
        width += glyph_width(p, layout);
    const uint8_t *tail = name;
    while (width > LCD_WIDTH) {
        width -= glyph_width(tail, layout);
        tail += glyph_bytes(tail);
        ++hidden;
    }
    if (elapsed == DISPLAY_NAME_END)
        return tail;
    if (!hidden)
        return name;
    unsigned cycle = (elapsed / 450u) % (2u * (hidden + 2u));
    unsigned step = cycle < hidden + 2u ? cycle : 2u * (hidden + 2u) - 1u - cycle;
    while (step > 1u) {
        name += glyph_bytes(name);
        --step;
    }
    return name;
}
static bool glyph_read(uint32_t address, uint8_t *glyph, unsigned count)
{
    if (!spi_nor_read(address, glyph, count))
        return false;
    for (unsigned i = 0; i < count; ++i)
        if (glyph[i] != 0xffu)
            return true;
    return false;
}
static unsigned ascii_safe(unsigned c)
{
    return c >= ' ' && c <= '~' ? c : '?';
}
void display_small_ascii(uint8_t *fb, unsigned page, unsigned x, const char *text, bool inverted)
{
    if (!fb || !text || page >= 8u)
        return;
    for (; x <= LCD_WIDTH - 6u && *text; ++text, x += 6u) {
        unsigned c = ascii_safe((unsigned char)*text);
        uint8_t glyph[6];
        uint8_t *dest = fb + page * LCD_WIDTH + x;
        /* NOR reads can partially fill the destination on failure. */
        if (c == ' ' || !glyph_read(SMALL_ASCII_BASE + 6u * (c - '!'),glyph,6u)) {
            char fallback[2] = {(char)c,0};
            frontpanel_draw_text_at(fb,page,x,fallback,false);
        } else memcpy(dest,glyph,sizeof glyph);
        if (inverted)
            for (unsigned i = 0; i < 6u; ++i)
                dest[i] = (uint8_t)~dest[i];
    }
}
void display_channel_name(uint8_t *fb, unsigned page, const uint8_t *name, uint32_t elapsed)
{
    if (!fb || !name || page >= 7u)
        return;
    struct font_layout layout = {0,16,0};
    for (const uint8_t *p = name; *p; p += glyph_bytes(p)) {
        if (gb_pair(p)) {
            layout = identify_font();
            break;
        }
    }
    unsigned x = 0;
    for (const uint8_t *p = visible_start(name,elapsed,layout); *p; p += glyph_bytes(p)) {
        unsigned width = glyph_width(p,layout);
        if (x + width > LCD_WIDTH)
            break;
        uint8_t *dest = fb + page * LCD_WIDTH + x;
        uint8_t glyph[32];
        if (gb_pair(p)) {
            unsigned slot = (p[0] - 0xa1u) * 94u + p[1] - 0xa1u;
            if (glyph_read(GB2312_BASE + 32u * slot,glyph,sizeof glyph)) {
                for (unsigned column = 0; column < layout.columns; ++column) {
                    unsigned i = column + layout.first_column;
                    unsigned pixels = (glyph[i] | (unsigned)glyph[i+16u] << 8) >> layout.shift;
                    dest[column] = (uint8_t)pixels;
                    dest[LCD_WIDTH+column] = (uint8_t)(pixels>>8);
                }
            } else frontpanel_draw_text_at(fb,page,x,"?",false);
        } else {
            unsigned c = ascii_safe(*p);
            if (c != ' ') {
                if (glyph_read(SMALL_ASCII_BASE + 6u * (c - '!'),glyph,6u)) {
                    for (unsigned column = 0; column < 6u; ++column) {
                        dest[column] = (uint8_t)(glyph[column]<<3);
                        dest[LCD_WIDTH+column] = glyph[column]>>5;
                    }
                } else {
                    char fallback[2] = {(char)c,0};
                    frontpanel_draw_text_at(fb,page,x,fallback,false);
                }
            }
        }
        x += width;
    }
}
char *format_frequency(char *text, uint32_t hz)
{
    char *out = format_decimal(text,hz/1000000u);
    *out++='.';
    return format_number(out,hz%1000000u/10u,5);
}
