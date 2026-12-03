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

#ifdef ENABLE_FMRADIO

#include <string.h>

#include "app/fm.h"
#include "driver/bk1080.h"
#include "driver/st7565.h"
#include "external/printf/printf.h"
#include "font.h"
#include "misc.h"
#include "settings.h"
#include "ui/fmradio.h"
#include "ui/helper.h"
#include "ui/inputbox.h"
#include "ui/ui.h"
#ifdef K10PRO_PORT
#include "k10_audio.h"
#include "k10_broadcast.h"
#include "k10_cw.h"
#include "k10_decode_source.h"
#ifdef K10PRO_FT8
#include "k10_ft8.h"
#endif
#endif

#ifdef K10PRO_PORT
static void display_decode(void)
{
    const bool morse = K10_CW_Active();
    const char *status = K10_CW_Status();
    const char *text = K10_CW_Text();
    const char *second = NULL;
#ifdef K10PRO_FT8
    if (!morse) {
        status = K10_FT8_Status();
        text = K10_FT8_Message(0);
        second = K10_FT8_Message(1);
    }
#endif
    char line[24];
    UI_PrintString(morse ? "Si4732 CW" : "Si4732 FT8", 0, 127, 0, 8);
#ifdef K10PRO_FT8
    if (!morse)
        sprintf(line, "%u kHz %uHz", K10_Broadcast_Frequency(), K10_FT8_Bin() * 25u / 4u);
    else
#endif
        sprintf(line, "%u kHz %dHz", K10_Broadcast_Frequency(), K10_Broadcast_Bfo());
    UI_PrintStringSmallNormal(line, 0, 0, 2);
    if (status)
        UI_PrintStringSmallNormal(status, 0, 0, 3);
    if (text && *text) {
        const int columns = LCD_WIDTH / (FONT_SMALL_WIDTH + 1);
        snprintf(line, sizeof line, "%.*s", columns, text);
        UI_PrintStringSmallNormal(line, 0, 0, 4);
        if (strlen(text) > (size_t)columns)
            second = text + columns;
        if (second) {
            snprintf(line, sizeof line, "%.*s", columns, second);
            UI_PrintStringSmallNormal(line, 0, 0, 5);
        }
    }
    if (K10_Audio_Active()) {
        sprintf(line, "电平 %u", K10_Audio_Peak());
        UI_PrintStringSmallNormal(line, 0, 0, 6);
    }
    UI_PrintStringSmallNormal("返回EXIT", 74, 0, 6);
}
#endif

void UI_DisplayFM(void)
{
    // Keep these labels in sync with the limits in driver/bk1080.c.
    static const char BandNames[][10] = {
#ifdef K10PRO_PORT
        "76-88M",
        "86-108M",
#else
        "87.5-108M",
        "76-108M",
        "76-90M",
        "64-76M",
#endif
    };
    char String[16];
    char *pPrintStr = String;
    UI_DisplayClear();

#ifdef ENABLE_FEAT_F4HWN
    UI_DisplayUnlockKeyboard(5);
#endif

#ifdef K10PRO_PORT
    const unsigned group = FM_K10Group();
    if (group && K10_DecodeSourceIsSi4732()) {
        display_decode();
        ST7565_BlitFullScreen();
        return;
    }
    const char *notice = FM_K10Notice();
#ifdef K10PRO_FT8
    if (group && !notice)
        notice = "换波段BAND";
#endif
    if (notice)
        UI_PrintStringSmallNormal(notice, 1, 0, 5);
    if (group) {
        static const char *const labels[] = {"长波", "中波", "短波"};
        UI_PrintString(labels[group - 1u], 0, 127, 0, 8);
        if (gInputBoxIndex) {
            memcpy(String, INPUTBOX_GetAscii(), gInputBoxIndex);
            strcpy(String + gInputBoxIndex, " kHz");
        } else
            sprintf(String, "%u kHz", K10_Broadcast_Frequency());
        UI_PrintString(String, 0, 127, 2, 8);
        const unsigned mode = K10_Broadcast_Mode();
        UI_PrintStringSmallNormal(mode == K10_BC_LSB ? "LSB" : mode == K10_BC_USB ? "USB" : "AM", 0, 0, 4);
        UI_PrintStringSmallNormal(K10_Broadcast_Status(), 26, 0, 4);
#ifdef K10PRO_FT8
        UI_PrintStringSmallNormal("#3 CW  #4 FT8", 1, 0, 6);
#else
        UI_PrintStringSmallNormal("换波段BAND  #3 CW", 1, 0, 6);
#endif
        ST7565_BlitFullScreen();
        return;
    }
#endif
    UI_PrintString("FM", 2, 0, 0, 8);

    UI_PrintStringSmallNormal(BandNames[gEeprom.FM_Band], 1, 0, 6);

    //uint8_t spacings[] = {20,10,5};
    //sprintf(String, "%d0k", spacings[gEeprom.FM_Space % 3]);
    //UI_PrintStringSmallNormal(String, 127 - 4*7, 0, 6);

    if (gAskToSave) {
        pPrintStr = "SAVE?";
    } else if (gAskToDelete) {
        pPrintStr = "DEL?";
    } else if (gFM_ScanState == FM_SCAN_OFF) {
        if (gEeprom.FM_IsMrMode) {
            sprintf(String, "MR(CH%02u)", gEeprom.FM_SelectedChannel + 1);
            pPrintStr = String;
        } else {
            pPrintStr = "VFO";
            for (unsigned int i = 0; i < FM_CHANNELS_MAX; i++) {
                if (gEeprom.FM_FrequencyPlaying == gFM_Channels[i]) {
                    sprintf(String, "VFO(CH%02u)", i + 1);
                    pPrintStr = String;
                    break;
                }
            }
        }
    } else if (gFM_AutoScan) {
        sprintf(String, "A-SCAN(%u)", gFM_ChannelPosition);
        pPrintStr = String;
    } else {
        pPrintStr = "M-SCAN";
    }

    UI_PrintString(pPrintStr, 0, 127, 3, 10); // memory, vfo, scan

    if (gAskToSave || (gEeprom.FM_IsMrMode && gInputBoxIndex > 0)) {
        if (gInputBoxIndex == 0) {
            sprintf(String, "CH-%02u", gFM_ChannelPosition + 1);
        } else {
            String[0] = 'C';
            String[1] = 'H';
            String[2] = '-';
            for (unsigned int i = 0; i < 2; i++)
                String[i + 3] = (gInputBox[i] == 10) ? '-' : gInputBox[i] + '0';
            String[5] = '\0';
        }
    } else if (gAskToDelete) {
        sprintf(String, "CH-%02u", gEeprom.FM_SelectedChannel + 1);
    } else {
        if (gInputBoxIndex == 0) {
            sprintf(String, "%3d.%d", gEeprom.FM_FrequencyPlaying / 10, gEeprom.FM_FrequencyPlaying % 10);
        } else {
            const char * ascii = INPUTBOX_GetAscii();
            sprintf(String, "%.3s.%.1s",ascii, ascii + 3);
        }

        UI_DisplayFrequency(String, 36, 1, gInputBoxIndex == 0);  // frequency
        ST7565_BlitFullScreen();
        return;
    }

    UI_PrintString(String, 0, 127, 1, 10);

    ST7565_BlitFullScreen();
}

#endif
