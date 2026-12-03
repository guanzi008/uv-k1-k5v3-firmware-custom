/* Copyright 2023 Dual Tachyon
 * https://github.com/DualTachyon
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 *     Unless required by applicable law or agreed to in writing, software
 *     distributed under the License is distributed on an "AS IS" BASIS,
 *     WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *     See the License for the specific language governing permissions and
 *     limitations under the License.
 */

#include <string.h>
#include <stddef.h>

#include "driver/st7565.h"
#include "external/printf/printf.h"
#include "font.h"
#include "fw_assets.h"
#include "ui/helper.h"
#include "ui/inputbox.h"
#include "misc.h"
#include "settings.h"
#ifdef K10PRO_PORT
#include "k10_font.h"
#endif

#if !defined(K10PRO_PORT) || defined(ENABLE_FEAT_F4HWN_OVERLAY_APPS) || defined(ENABLE_FEAT_F4HWN_MULTIBOOT)
#define APPLICATION_TEXT_ENTRIES(X) \
    X(UI_TEXT_APP_TITLE, UI_LABEL("F4HWN APPS", "扩展应用")) \
    X(UI_TEXT_APP_ERROR, UI_LABEL("APP ERROR", "应用错误")) \
    X(UI_TEXT_NO_APPS, UI_LABEL("NO APPS", "无应用")) \
    X(UI_TEXT_BAD_SLOT, UI_LABEL("BAD SLOT", "槽位异常")) \
    X(UI_TEXT_NO_APP, UI_LABEL("NO APP", "无应用")) \
    X(UI_TEXT_UPDATE_APP, UI_LABEL("UPDATE APP", "升级应用")) \
    X(UI_TEXT_UPDATE_FIRMWARE, UI_LABEL("UPDATE FIRMWARE", "升级固件")) \
    X(UI_TEXT_REINSTALL_APP, UI_LABEL("REINSTALL APP", "重装应用")) \
    X(UI_TEXT_AUTH, UI_LABEL("AUTH", "校验")) \
    X(UI_TEXT_NOT_SUPPORTED, UI_LABEL("NOT SUPPORTED", "不支持")) \
    X(UI_TEXT_ERROR, UI_LABEL("ERROR", "错误"))
#else
#define APPLICATION_TEXT_ENTRIES(X)
#endif

#if !defined(K10PRO_PORT) || defined(ENABLE_FEAT_F4HWN_FULL_WATCH)
#define FULL_WATCH_TEXT_ENTRIES(X) \
    X(UI_TEXT_TRIPLE_WATCH, UI_LABEL("TRIPLE WATCH", "三守候")) \
    X(UI_TEXT_QUAD_WATCH, UI_LABEL("QUAD WATCH", "四守候"))
#else
#define FULL_WATCH_TEXT_ENTRIES(X)
#endif

#define UI_TEXT_ENTRIES(X) \
    X(UI_TEXT_VFO_NORMAL, "") \
    X(UI_TEXT_VFO_BUSY, UI_LABEL("BUSY", "信道忙")) \
    X(UI_TEXT_VFO_BAT_LOW, UI_LABEL("BAT LOW", "电量低")) \
    X(UI_TEXT_VFO_TX_DISABLE, UI_LABEL("TX DISABLE", "禁止发射")) \
    X(UI_TEXT_VFO_TIMEOUT, UI_LABEL("TIMEOUT", "发射超时")) \
    X(UI_TEXT_VFO_VOLT_HIGH, UI_LABEL("VOLT HIGH", "电压过高")) \
    X(UI_TEXT_LOW_BATTERY, UI_LABEL("LOW BATTERY", "电量不足")) \
    X(UI_TEXT_SCAN_LIST, UI_LABEL("SCAN LIST ", "扫描组 ")) \
    FULL_WATCH_TEXT_ENTRIES(X) \
    X(UI_TEXT_UNLOCK_KEYBOARD, UI_LABEL("UNLOCK KEYBOARD", "长按#解锁")) \
    X(UI_TEXT_SCANNER_SAVE_PROMPT, UI_LABEL("Save?", "保存？")) \
    X(UI_TEXT_SCANNER_SAVE_PREFIX, UI_LABEL("Save:", "保存 ")) \
    X(UI_TEXT_SCANNER_SEARCH_FREQ, UI_LABEL("Search Freq", "搜索频率")) \
    X(UI_TEXT_SCANNER_SEARCH_TONE, UI_LABEL("Search Tone", "搜索亚音")) \
    X(UI_TEXT_SCANNER_COMPLETE, UI_LABEL("Scan Complete", "扫描完成")) \
    X(UI_TEXT_SCANNER_FAILED, UI_LABEL("Scan Failed", "扫描失败")) \
    X(UI_TEXT_SCANNER_FREQ_UNKNOWN, UI_LABEL("Freq:---.-----", "频率 ---.-----")) \
    X(UI_TEXT_SCANNER_TONE_UNKNOWN, UI_LABEL("Tone:---", "亚音 ---")) \
    X(UI_TEXT_SCANNER_TONE_NONE, UI_LABEL("Tone:None", "亚音 无")) \
    X(UI_TEXT_PRESS_ANY_KEY, UI_LABEL("Press any key", "请按任意键")) \
    APPLICATION_TEXT_ENTRIES(X)

#if defined(K10PRO_PORT) && !defined(ENABLE_FEAT_F4HWN_FW_ASSETS)
/* Keep strings adjacent and index their byte offsets on the K10. */
#define UI_TEXT_MEMBER(id, value) char id[sizeof(value)];
struct ui_text_bank { UI_TEXT_ENTRIES(UI_TEXT_MEMBER) };
#undef UI_TEXT_MEMBER
#define UI_TEXT_INIT(id, value) .id = value,
static const struct ui_text_bank gUiText = { UI_TEXT_ENTRIES(UI_TEXT_INIT) };
#undef UI_TEXT_INIT
#define UI_TEXT_OFFSET(id, value) [id] = offsetof(struct ui_text_bank, id),
static const uint8_t gUiTextOffsets[UI_TEXT_COUNT] = { UI_TEXT_ENTRIES(UI_TEXT_OFFSET) };
#undef UI_TEXT_OFFSET
#define UI_TEXT_CHECK(id, value) _Static_assert(offsetof(struct ui_text_bank, id) <= UINT8_MAX, "K10 UI text offset");
UI_TEXT_ENTRIES(UI_TEXT_CHECK)
#undef UI_TEXT_CHECK
#else
#define UI_TEXT_INIT(id, value) [id] = value,
static const char gUiText[UI_TEXT_COUNT][UI_TEXT_SIZE] FW_ASSET = { UI_TEXT_ENTRIES(UI_TEXT_INIT) };
#undef UI_TEXT_INIT
#endif
#undef UI_TEXT_ENTRIES
#undef APPLICATION_TEXT_ENTRIES
#undef FULL_WATCH_TEXT_ENTRIES

void UI_LoadText(char *buffer, uint32_t size, UI_Text_t text)
{
    if (size == 0u)
        return;

    if ((unsigned)text >= UI_TEXT_COUNT)
    {
        buffer[0] = '\0';
        return;
    }

#if defined(K10PRO_PORT) && !defined(ENABLE_FEAT_F4HWN_FW_ASSETS)
    const char *message = (const char *)&gUiText + gUiTextOffsets[text];
    uint32_t remaining = MIN(size, UI_TEXT_SIZE);
    while (--remaining && *message)
        *buffer++ = *message++;
    *buffer = '\0';
#else
    FW_ASSETS_ReadStr(buffer, gUiText[text], MIN(size, sizeof(gUiText[0])));
#endif
}


void UI_GenerateChannelStringEx(char *pString, const bool bShowPrefix, const uint16_t ChannelNumber)
{
    if (gInputBoxIndex > 0) {
        for (unsigned int i = 0; i < 4; i++) {
            pString[i] = (gInputBox[i] == 10) ? '-' : gInputBox[i] + '0';
        }

        pString[4] = 0;
        return;
    }

    if (bShowPrefix) {
        // BUG here? Prefixed NULLs are allowed
        sprintf(pString, "CH-%04u", ChannelNumber + 1);
    } else if (ChannelNumber == MR_CHANNEL_LAST + 1) {
        strcpy(pString, UI_LABEL("None", "无"));
    } else if (ChannelNumber == 0xFFFF) {
        strcpy(pString, UI_LABEL("NULL", "空"));
    } else {
        sprintf(pString, "%04u", ChannelNumber + 1);
    }
}

void UI_PrintStringBuffer(const char *pString, uint8_t *buffer, const uint8_t *font)
{
    const size_t Length = strlen(pString);
    const unsigned int char_spacing = FONT_SMALL_WIDTH + 1u;
#if defined(K10PRO_PORT) && defined(ENABLE_SMALL_BOLD) && !defined(ENABLE_FEAT_F4HWN_FW_ASSETS)
    const bool bold = font == FONT_SMALL_BOLD;
    font = FONT_SMALL_NORMAL;
#endif
    for (size_t i = 0; i < Length; i++) {
        const unsigned int index = pString[i] - ' ' - 1;
        if (pString[i] > ' ' && pString[i] < 127) {
            const uint32_t offset = i * char_spacing + 1;
#ifdef ENABLE_FEAT_F4HWN_FW_ASSETS
            FW_ASSETS_Read(font + index * FONT_SMALL_WIDTH,
                           buffer + offset, FONT_SMALL_WIDTH);
#else
            uint16_t bit = index * FONT_SMALL_WIDTH * 7u;
#if defined(K10PRO_PORT) && defined(ENABLE_SMALL_BOLD)
            uint8_t previous = 0;
#endif

            for (uint8_t column = 0; column < FONT_SMALL_WIDTH; column++) {
                const uint16_t byte = bit >> 3;
                const uint16_t packed = font[byte] | ((uint16_t)font[byte + 1u] << 8);
                const uint8_t pixels = (packed >> (bit & 7u)) & 0x7Fu;
#if defined(K10PRO_PORT) && defined(ENABLE_SMALL_BOLD)
                buffer[offset + column] = pixels | previous;
                previous = bold ? pixels : 0;
#else
                buffer[offset + column] = pixels;
#endif
                bit += 7u;
            }
#endif
        }
    }
}

#ifdef ENABLE_FEAT_F4HWN_SET_FNT
void UI_PrintStringWithFont(const char *pString, uint8_t Start, uint8_t End,
                            uint8_t Line, uint8_t Width, uint8_t font)
#else
void UI_PrintString(const char *pString, uint8_t Start, uint8_t End, uint8_t Line, uint8_t Width)
#endif
{
    size_t i;
    size_t Length = strlen(pString);

#ifdef K10PRO_PORT
    if ((uint8_t)pString[0] >= 0xa1) {
        K10_FONT_DrawText(pString, Length, Start, End, Line, true);
        return;
    }
#endif

    if (End > Start)
    {
        const size_t available = (size_t)End - Start + 1u;
        const size_t required = Length * Width;

        if (available > required)
            Start += (available - required) / 2u;
    }

    for (i = 0; i < Length; i++)
    {
        const unsigned int ofs   = (unsigned int)Start + (i * Width);
        if (pString[i] > ' ' && pString[i] < 127)
        {
            const unsigned int index = pString[i] - ' ' - 1;
            #ifdef ENABLE_FEAT_F4HWN_SET_FNT
                FONT_DrawBigGlyphWithVariant(font, index,
                                             gFrameBuffer[Line + 0] + ofs,
                                             gFrameBuffer[Line + 1] + ofs);
            #else
                FONT_DrawBigGlyph(index,
                                  gFrameBuffer[Line + 0] + ofs,
                                  gFrameBuffer[Line + 1] + ofs);
            #endif
        }
    }
}

#ifdef ENABLE_FEAT_F4HWN_SET_FNT
void UI_PrintString(const char *pString, uint8_t Start, uint8_t End, uint8_t Line, uint8_t Width)
{
    UI_PrintStringWithFont(pString, Start, End, Line, Width, UI_FONT_SETTING);
}
#endif

void UI_PrintStringSmall(const char *pString, uint8_t Start, uint8_t End, uint8_t Line, const uint8_t *font)
{
    const size_t Length = strlen(pString);
    const unsigned int char_spacing = FONT_SMALL_WIDTH + 1u;

#ifdef K10PRO_PORT
    if ((uint8_t)pString[0] >= 0xa1) {
        K10_FONT_DrawText(pString, Length, Start, End, Line, false);
        return;
    }
#endif

    if (End > Start) {
        Start += (((End - Start) - Length * char_spacing) + 1) / 2;
    }

    UI_PrintStringBuffer(pString, gFrameBuffer[Line] + Start, font);
}


void UI_PrintStringSmallNormal(const char *pString, uint8_t Start, uint8_t End, uint8_t Line)
{
    UI_PrintStringSmall(pString, Start, End, Line, FONT_GetSmallFont(UI_FONT_SETTING, false));
}

void UI_PrintStringSmallNormalInverse(const char *pString, uint8_t Start, uint8_t End, uint8_t Line)
{
    // First draw the string normally
    UI_PrintStringSmallNormal(pString, Start, End, Line);

    // Now invert the framebuffer bits for the rendered area
    uint8_t len = strlen(pString);
    uint8_t char_width = 7; // small font is typically 6px wide

    uint8_t x_start = Start;
    uint8_t x_end   = Start + (len * char_width) + 1;

    if (End != 0 && x_end > End)
        x_end = End;

    //gFrameBuffer[Line][x_start - 2] ^= 0x3E;
    gFrameBuffer[Line][x_start - 1] ^= 0x7F;
    //gFrameBuffer[Line][x_start - 1] ^= 0xFF;
    for (uint8_t x = x_start; x < x_end; x++)
    {
        gFrameBuffer[Line][x] ^= 0xFF;
        gFrameBuffer[Line - 1][x] ^= 0x80;
    }
    //gFrameBuffer[Line][x_end + 0] ^= 0xFF;
    gFrameBuffer[Line][x_end + 0] ^= 0x7F;
    //gFrameBuffer[Line][x_end + 1] ^= 0x3E;
}


void UI_PrintStringSmallBold(const char *pString, uint8_t Start, uint8_t End, uint8_t Line)
{
    UI_PrintStringSmall(pString, Start, End, Line, FONT_GetSmallFont(UI_FONT_SETTING, true));
}

void UI_PrintStringSmallBufferNormal(const char *pString, uint8_t * buffer)
{
    UI_PrintStringBuffer(pString, buffer, FONT_GetSmallFont(UI_FONT_SETTING, false));
}

void UI_PrintStringSmallBufferBold(const char *pString, uint8_t * buffer)
{
    UI_PrintStringBuffer(pString, buffer, FONT_GetSmallFont(UI_FONT_SETTING, true));
}

#ifdef ENABLE_FEAT_F4HWN_SET_FNT
void UI_DisplayFrequencyWithFont(const char *string, uint8_t X, uint8_t Y,
                                 bool center, uint8_t font)
#else
void UI_DisplayFrequency(const char *string, uint8_t X, uint8_t Y, bool center)
#endif
{
#ifndef ENABLE_FEAT_F4HWN_SET_FNT
    const uint8_t font = FONT_BIG_DIGITS_DEFAULT;
#endif
    const unsigned int char_width  = 13;
    uint8_t           *pFb0        = gFrameBuffer[Y] + X;
    uint8_t           *pFb1        = pFb0 + 128;
    bool               bCanDisplay = false;

    uint8_t len = strlen(string);
    for(int i = 0; i < len; i++) {
        char c = string[i];
        if(c=='-') c = '9' + 1;
        if (bCanDisplay || c != ' ')
        {
            bCanDisplay = true;
            if(c>='0' && c<='9' + 1) {
                FONT_DrawBigDigit(font, c - '0', pFb0, pFb1);
            }
            else if(c=='.') {
                *pFb1 = 0x60; pFb0++; pFb1++;
                *pFb1 = 0x60; pFb0++; pFb1++;
                *pFb1 = 0x60; pFb0++; pFb1++;
                continue;
            }

        }
        else if (center) {
            pFb0 -= 6;
            pFb1 -= 6;
        }
        pFb0 += char_width;
        pFb1 += char_width;
    }
}

#ifdef ENABLE_FEAT_F4HWN_SET_FNT
// Big digits in the SetFnt font, for every screen. Kept as a function because
// overlay apps call it through the app API and must follow the setting too.
void UI_DisplayFrequency(const char *string, uint8_t X, uint8_t Y, bool center)
{
    UI_DisplayFrequencyWithFont(string, X, Y, center, UI_FONT_SETTING);
}
#endif

void UI_DrawPixelBuffer(uint8_t (*buffer)[128], uint8_t x, uint8_t y, bool black)
{
    const uint8_t pattern = 1 << (y % 8);
    if(black)
        buffer[y/8][x] |= pattern;
    else
        buffer[y/8][x] &= ~pattern;
}

static void sort(int16_t *a, int16_t *b)
{
    if(*a > *b) {
        int16_t t = *a;
        *a = *b;
        *b = t;
    }
}

#ifdef ENABLE_FEAT_F4HWN
    /*
    void UI_DrawLineDottedBuffer(uint8_t (*buffer)[128], int16_t x1, int16_t y1, int16_t x2, int16_t y2, bool black)
    {
        if(x2==x1) {
            sort(&y1, &y2);
            for(int16_t i = y1; i <= y2; i+=2) {
                UI_DrawPixelBuffer(buffer, x1, i, black);
            }
        } else {
            const int multipl = 1000;
            int a = (y2-y1)*multipl / (x2-x1);
            int b = y1 - a * x1 / multipl;

            sort(&x1, &x2);
            for(int i = x1; i<= x2; i+=2)
            {
                UI_DrawPixelBuffer(buffer, i, i*a/multipl +b, black);
            }
        }
    }
    */

    void PutPixel(uint8_t x, uint8_t y, bool fill) {
      UI_DrawPixelBuffer(gFrameBuffer, x, y, fill);
    }

    void PutPixelStatus(uint8_t x, uint8_t y, bool fill) {
      UI_DrawPixelBuffer(&gStatusLine, x, y, fill);
    }

    void GUI_DisplaySmallest(const char *pString, uint8_t x, uint8_t y,
                                    bool statusbar, bool fill) {
      uint8_t c;
      uint8_t pixels;
      const uint8_t *p = (const uint8_t *)pString;

      while ((c = *p++) && c != '\0') {
        uint8_t glyph[3];

        c -= 0x20;
        FW_ASSETS_Read(gFont3x5[c], glyph, sizeof(glyph));
        for (int i = 0; i < 3; ++i) {
          pixels = glyph[i];
          for (int j = 0; j < 6; ++j) {
            if (pixels & 1) {
              if (statusbar)
                PutPixelStatus(x + i, y + j, fill);
              else
                PutPixel(x + i, y + j, fill);
            }
            pixels >>= 1;
          }
        }
        x += 4;
      }
    }

    void GUI_DisplaySmallestInverse(const char *pString, uint8_t x, uint8_t Line,
                                bool statusbar, bool fill, uint8_t end)
    {
        // First draw the string normally
        GUI_DisplaySmallest(pString, x, (Line * 8) + 1, statusbar, fill);

        // Now invert the framebuffer/statusline bits for the rendered area
        uint8_t start = (x - 2);
        uint8_t *buffer = statusbar ? gStatusLine : gFrameBuffer[Line];

        buffer[start] ^= 0x3E;
        for (uint8_t i = start + 1; i < end; i++) {
            buffer[i] ^= 0x7F;
        }
        buffer[end] ^= 0x3E;
    }

    void UI_DisplayUnlockKeyboard(uint8_t shift) {
        if (gEeprom.KEY_LOCK && gKeypadLocked > 0)
        {   // tell user how to unlock the keyboard
            char text[UI_TEXT_SIZE];

            UI_LoadText(text, sizeof(text), UI_TEXT_UNLOCK_KEYBOARD);
            UI_PrintStringSmallBold(text, 12, 0, shift);

            /*
            for (uint8_t i = 12; i < 116; i++)
            {
                gFrameBuffer[shift][i] ^= 0xFF;
            }
            */
        }
    }

    bool IsEmptyName(const char *name, uint8_t len) {
        if (name[0] == '\0' || name[0] == '\xff')
            return true;
        for (uint8_t i = 0; i < len; i++) {
            if (name[i] != ' ' && name[i] != '\xff' && name[i] != '\0')
                return false;
        }
        return true;
    }
#endif
    
void UI_DrawLineBuffer(uint8_t (*buffer)[128], int16_t x1, int16_t y1, int16_t x2, int16_t y2, bool black)
{
    if(x2==x1) {
        sort(&y1, &y2);
        for(int16_t i = y1; i <= y2; i++) {
            UI_DrawPixelBuffer(buffer, x1, i, black);
        }
    } else {
        const int multipl = 1000;
        int a = (y2-y1)*multipl / (x2-x1);
        int b = y1 - a * x1 / multipl;

        sort(&x1, &x2);
        for(int i = x1; i<= x2; i++)
        {
            UI_DrawPixelBuffer(buffer, i, i*a/multipl +b, black);
        }
    }
}

void UI_DrawRectangleBuffer(uint8_t (*buffer)[128], int16_t x1, int16_t y1, int16_t x2, int16_t y2, bool black)
{
    UI_DrawLineBuffer(buffer, x1,y1, x1,y2, black);
    UI_DrawLineBuffer(buffer, x1,y1, x2,y1, black);
    UI_DrawLineBuffer(buffer, x2,y1, x2,y2, black);
    UI_DrawLineBuffer(buffer, x1,y2, x2,y2, black);
}


void UI_DisplayPopup(const char *string)
{
    UI_DisplayClear();

    // for(uint8_t i = 1; i < 5; i++) {
    //  memset(gFrameBuffer[i]+8, 0x00, 111);
    // }

    // for(uint8_t x = 10; x < 118; x++) {
    //  UI_DrawPixelBuffer(x, 10, true);
    //  UI_DrawPixelBuffer(x, 46-9, true);
    // }

    // for(uint8_t y = 11; y < 37; y++) {
    //  UI_DrawPixelBuffer(10, y, true);
    //  UI_DrawPixelBuffer(117, y, true);
    // }
    // DrawRectangle(9,9, 118,38, true);
    UI_PrintString(string, 9, 118, 2, 8);
    UI_PrintStringSmallNormal(UI_LABEL("Press EXIT", "按退出键"), 9, 118, 6);
}

void UI_DisplayClear(void)
{
    memset(gFrameBuffer, 0, sizeof(gFrameBuffer));
}

void UI_StatusClear(void)
{
    memset(gStatusLine, 0, sizeof(gStatusLine));
}

#if defined(ENABLE_FEAT_F4HWN_MULTIBOOT) || defined(ENABLE_FEAT_F4HWN_OVERLAY_APPS)
/* Shared bottom row for the Apps and Multiboot selectors. The EXIT action
 * ends at x=124; both key capsules and labels keep their original positions. */
void UI_DrawMenuKeyHints(const char *act_menu, const char *act_exit)
{
    const uint8_t sp = 6u;
    const uint8_t ae = (uint8_t)strlen(act_exit);
    const uint8_t xm = 4u;
    const uint8_t xe = (uint8_t)(124u - ae * 4u - sp - 16u);

    GUI_DisplaySmallestInverse("MENU", xm, 6, false, true, (uint8_t)(xm + 16u));
    GUI_DisplaySmallest(act_menu, (uint8_t)(xm + 16u + sp), 49, false, true);

    GUI_DisplaySmallestInverse("EXIT", xe, 6, false, true, (uint8_t)(xe + 16u));
    GUI_DisplaySmallest(act_exit, (uint8_t)(xe + 16u + sp), 49, false, true);
}
#endif
