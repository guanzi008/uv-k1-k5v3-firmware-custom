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

#include "app/action.h"
#include "app/fm.h"
#include "app/generic.h"
#include "audio.h"
#include "driver/bk1080.h"
#include "driver/bk4819.h"
#include "driver/py25q16.h"
#include "driver/gpio.h"
#include "functions.h"
#include "misc.h"
#include "settings.h"
#ifdef K10PRO_PORT
#include "k10/si4732/si4732.h"
#include "k10_broadcast.h"
#include "k10_cw.h"
#include "k10_decode_source.h"
#ifdef K10PRO_FT8
#include "k10_ft8.h"
#endif
#include "k10_memory.h"
#include "k10_rx.h"
#endif
#include "ui/inputbox.h"
#include "ui/ui.h"

uint16_t          gFM_Channels[FM_CHANNELS_MAX];
#ifdef ENABLE_FMRADIO_EMBEDDED
bool              gFmRadioMode;
uint8_t           gFmRadioCountdown_500ms;
volatile uint16_t gFmPlayCountdown_10ms;
volatile int8_t   gFM_ScanState;
bool              gFM_AutoScan;
uint8_t           gFM_ChannelPosition;
bool              gFM_FoundFrequency;
uint16_t          gFM_RestoreCountdown_10ms;

#ifdef K10PRO_PORT
static uint8_t radio_group;
static bool radio_only;
static const char *radio_notice;
#endif

const uint8_t BUTTON_STATE_PRESSED = 1 << 0;
const uint8_t BUTTON_STATE_HELD = 1 << 1;

const uint8_t BUTTON_EVENT_PRESSED = BUTTON_STATE_PRESSED;
const uint8_t BUTTON_EVENT_HELD = BUTTON_STATE_PRESSED | BUTTON_STATE_HELD;
const uint8_t BUTTON_EVENT_SHORT =  0;
const uint8_t BUTTON_EVENT_LONG =  BUTTON_STATE_HELD;

static void Key_FUNC(KEY_Code_t Key, uint8_t state);
#endif

bool FM_CheckValidChannel(uint8_t Channel)
{
    return  Channel < ARRAY_SIZE(gFM_Channels) && 
            gFM_Channels[Channel] >= BK1080_GetFreqLoLimit(gEeprom.FM_Band) && 
#ifdef K10PRO_PORT
            gFM_Channels[Channel] <= BK1080_GetFreqHiLimit(gEeprom.FM_Band);
#else
            gFM_Channels[Channel] < BK1080_GetFreqHiLimit(gEeprom.FM_Band);
#endif
}

uint8_t FM_FindNextChannel(uint8_t Channel, uint8_t Direction)
{
    for (unsigned i = 0; i < ARRAY_SIZE(gFM_Channels); i++) {
        if (Channel == 0xFF)
            Channel = ARRAY_SIZE(gFM_Channels) - 1;
        else if (Channel >= ARRAY_SIZE(gFM_Channels))
            Channel = 0;
        if (FM_CheckValidChannel(Channel))
            return Channel;
        Channel += Direction;
    }

    return 0xFF;
}

int FM_ConfigureChannelState(void)
{
    gEeprom.FM_FrequencyPlaying = gEeprom.FM_SelectedFrequency;

    if (gEeprom.FM_IsMrMode) {
        const uint8_t Channel = FM_FindNextChannel(gEeprom.FM_SelectedChannel, FM_CHANNEL_UP);
        if (Channel == 0xFF) {
            gEeprom.FM_IsMrMode = false;
            return -1;
        }
        gEeprom.FM_SelectedChannel  = Channel;
        gEeprom.FM_FrequencyPlaying = gFM_Channels[Channel];
    }

    return 0;
}

#ifdef K10PRO_PORT
void FM_K10Load(void)
{
    uint8_t region;
    PY25Q16_ReadBuffer(0x13030u, &region, 1);
    gEeprom.FM_Band = region != 0;
    const unsigned vfo = K10_Broadcast_FmFrequency(0) / 10u;
    const unsigned slot = K10_Broadcast_FmBookmark();
    gEeprom.FM_SelectedFrequency =
        vfo >= BK1080_GetFreqLoLimit(gEeprom.FM_Band) && vfo <= BK1080_GetFreqHiLimit(gEeprom.FM_Band)
        ? vfo : BK1080_GetFreqLoLimit(gEeprom.FM_Band);
    gEeprom.FM_SelectedChannel = slot ? slot - 1u : 0;
    gEeprom.FM_IsMrMode = slot != 0;
    for (unsigned i = 0; i < FM_CHANNELS_MAX; ++i) {
        const unsigned saved = K10_Broadcast_FmFrequency(i + 1u);
        gFM_Channels[i] = saved ? saved / 10u : UINT16_MAX;
    }
    FM_ConfigureChannelState();
}
#endif

#ifdef ENABLE_FMRADIO_EMBEDDED
void FM_SetFrequency(void)
{
#ifdef K10PRO_PORT
    AUDIO_AudioPathOff();
    gEnableSpeaker = false;
#endif
    BK1080_SetFrequency(gEeprom.FM_FrequencyPlaying, gEeprom.FM_Band/*, gEeprom.FM_Space*/);
}

void FM_TurnOff(void)
{
#ifdef K10PRO_PORT
    if (gFmRadioMode)
        (void)FM_K10SaveSelection();
    K10_Broadcast_Shutdown();
    FM_K10StopDecode();
    radio_group = 0;
    radio_notice = NULL;
#endif
    gFmRadioMode              = false;
    gFM_ScanState             = FM_SCAN_OFF;
    gFM_RestoreCountdown_10ms = 0;

    AUDIO_AudioPathOff();
    gEnableSpeaker = false;

    BK1080_Init0();

    // Enable relevant LNA based on VFO frequency
    BK4819_PickRXFilterPathBasedOnFrequency(gRxVfo->freq_config_RX.Frequency);
#ifdef K10PRO_PORT
    K10_RX_RestoreAudio();
#endif


    gUpdateStatus  = true;

    #ifdef ENABLE_FEAT_F4HWN_RESUME_STATE
        gEeprom.CURRENT_STATE = 0;
        SETTINGS_WriteCurrentState();
    #endif
}

void FM_EraseChannels(void)
{
#ifndef K10PRO_PORT
    uint8_t clearBuf[128];
    memset(clearBuf, 0xFF, sizeof(clearBuf));
    PY25Q16_WriteBuffer(0x00A028, clearBuf, sizeof(clearBuf), false);
#endif

    memset(gFM_Channels, 0xFF, sizeof(gFM_Channels));
}

uint16_t FM_WrapFrequency(uint16_t Frequency) {
    const uint16_t freqLoLimit = BK1080_GetFreqLoLimit(gEeprom.FM_Band);
    const uint16_t freqHiLimit = BK1080_GetFreqHiLimit(gEeprom.FM_Band);

    if (Frequency < freqLoLimit)
        return freqHiLimit;
    else if (Frequency > freqHiLimit)
        return freqLoLimit;

    return Frequency;
}

void FM_Tune(uint16_t Frequency, int8_t Step, bool bFlag)
{
    AUDIO_AudioPathOff();

    gEnableSpeaker = false;

    gFmPlayCountdown_10ms = (gFM_ScanState == FM_SCAN_OFF) ? fm_play_countdown_noscan_10ms : fm_play_countdown_scan_10ms;

    gScheduleFM                 = false;
    gFM_FoundFrequency          = false;
    gAskToSave                  = false;
    gAskToDelete                = false;
    gEeprom.FM_FrequencyPlaying = Frequency;

    if (!bFlag) {
        Frequency += Step;
        Frequency = FM_WrapFrequency(Frequency);

        gEeprom.FM_FrequencyPlaying = Frequency;
    }

    gFM_ScanState = Step;

    FM_SetFrequency();
}

void FM_AudioPathOn(void) {
#ifdef K10PRO_PORT
    if (!BK1080_K10Active()) {
        AUDIO_AudioPathOff();
        gEnableSpeaker = false;
        return;
    }
    BK4819_SetAF(BK4819_AF_MUTE);
#endif
    AUDIO_AudioPathOn();
    gEnableSpeaker = true;
}

void FM_PlayAndUpdate(void)
{
    gFM_ScanState = FM_SCAN_OFF;

    if (gFM_AutoScan) {
        gEeprom.FM_IsMrMode        = true;
        gEeprom.FM_SelectedChannel = 0;
    }

    FM_ConfigureChannelState();
    FM_SetFrequency();
#ifdef K10PRO_PORT
    if (BK1080_K10Active())
#endif
    SETTINGS_SaveFM();

    gFmPlayCountdown_10ms = 0;
    gScheduleFM           = false;
    gAskToSave            = false;

    BACKLIGHT_TurnOn();
    FM_AudioPathOn();
}

void FM_CancelScan(void)
{
#ifdef K10PRO_PORT
    if (gFM_AutoScan) {
        gFM_AutoScan = false;
        FM_K10Load();
    }
#endif
    FM_PlayAndUpdate();
}
#endif

int FM_CheckFrequencyLock(uint16_t Frequency, uint16_t LowerLimit)
{
    const uint16_t Test2     = BK1080_ReadRegister(BK1080_REG_07);
    const uint16_t Deviation = BK1080_REG_07_GET_FREQD(Test2);

    // Helper macro to update globals and return
    #define RETURN(val) \
        do { \
            BK1080_FrequencyDeviation = Deviation; \
            BK1080_BaseFrequency      = Frequency; \
            return (val); \
        } while (0)

    if (BK1080_REG_07_GET_SNR(Test2) <= 2)
        RETURN(-1);

    const uint16_t Status = BK1080_ReadRegister(BK1080_REG_10);
    if ((Status & BK1080_REG_10_MASK_AFCRL) != BK1080_REG_10_AFCRL_NOT_RAILED ||
        BK1080_REG_10_GET_RSSI(Status) < 10)
        RETURN(-1);

    if (Deviation >= 280 && Deviation <= 3815)
        RETURN(-1);

    // Scanning upward: previous deviation was negative (bit 11 set) or near zero
    if (Frequency > LowerLimit && (Frequency - BK1080_BaseFrequency) == 1) {
        if (BK1080_FrequencyDeviation & 0x800 || BK1080_FrequencyDeviation < 20)
            RETURN(-1);
    }

    // Scanning downward: previous deviation was positive or saturated high
    if (Frequency >= LowerLimit && (BK1080_BaseFrequency - Frequency) == 1) {
        if ((BK1080_FrequencyDeviation & 0x800) == 0 || BK1080_FrequencyDeviation > 4075)
            RETURN(-1);
    }

    #undef RETURN

    BK1080_FrequencyDeviation = Deviation;
    BK1080_BaseFrequency      = Frequency;
    return 0;
}

#ifdef ENABLE_FMRADIO_EMBEDDED
static void Key_DIGITS(KEY_Code_t Key, uint8_t state)
{
    enum { STATE_FREQ_MODE, STATE_MR_MODE, STATE_SAVE };

    if (state == BUTTON_EVENT_SHORT && !gWasFKeyPressed) {
        uint8_t State;

        if (gAskToDelete) {
            gBeepToPlay = BEEP_500HZ_60MS_DOUBLE_BEEP_OPTIONAL;
            return;
        }

        if (gAskToSave) {
            State = STATE_SAVE;
        }
        else {
            if (gFM_ScanState != FM_SCAN_OFF) {
                gBeepToPlay = BEEP_500HZ_60MS_DOUBLE_BEEP_OPTIONAL;
                return;
            }

            State = gEeprom.FM_IsMrMode ? STATE_MR_MODE : STATE_FREQ_MODE;
        }

        INPUTBOX_Append(Key);
        gKeyInputCountdown = key_input_timeout_500ms;

        gRequestDisplayScreen = DISPLAY_FM;

        if (State == STATE_FREQ_MODE) {
            if (gInputBoxIndex == 1) {
                if (gInputBox[0] > 1) {
                    gInputBox[1] = gInputBox[0];
                    gInputBox[0] = 0;
                    gInputBoxIndex = 2;
                }
            }
            else if (gInputBoxIndex > 3) {
                uint32_t Frequency;

                gInputBoxIndex = 0;
                gKeyInputCountdown = 1;

                Frequency = StrToUL(INPUTBOX_GetAscii());

                if (Frequency < BK1080_GetFreqLoLimit(gEeprom.FM_Band) || BK1080_GetFreqHiLimit(gEeprom.FM_Band) < Frequency) {
                    gBeepToPlay           = BEEP_500HZ_60MS_DOUBLE_BEEP_OPTIONAL;
                    gRequestDisplayScreen = DISPLAY_FM;
                    return;
                }

                gEeprom.FM_SelectedFrequency = (uint16_t)Frequency;
#ifdef ENABLE_VOICE
                gAnotherVoiceID = (VOICE_ID_t)Key;
#endif
                gEeprom.FM_FrequencyPlaying = gEeprom.FM_SelectedFrequency;
                FM_SetFrequency();
                gRequestSaveFM = true;
                return;
            }
        }
        else if (gInputBoxIndex == 2) {
            uint8_t Channel;

            gInputBoxIndex = 0;
            gKeyInputCountdown = 1;
            
            Channel = ((gInputBox[0] * 10) + gInputBox[1]) - 1;

            if (State == STATE_MR_MODE) {
                if (FM_CheckValidChannel(Channel)) {
#ifdef ENABLE_VOICE
                    gAnotherVoiceID = (VOICE_ID_t)Key;
#endif
                    gEeprom.FM_SelectedChannel = Channel;
                    gEeprom.FM_FrequencyPlaying = gFM_Channels[Channel];
                    FM_SetFrequency();
                    gRequestSaveFM = true;
                    return;
                }
            }
            else if (Channel < FM_CHANNELS_MAX) {
#ifdef ENABLE_VOICE
                gAnotherVoiceID = (VOICE_ID_t)Key;
#endif
                gRequestDisplayScreen = DISPLAY_FM;
                gInputBoxIndex = 0;
                gFM_ChannelPosition = Channel;
                return;
            }

            gBeepToPlay = BEEP_500HZ_60MS_DOUBLE_BEEP_OPTIONAL;
            return;
        }

#ifdef ENABLE_VOICE
        gAnotherVoiceID = (VOICE_ID_t)Key;
#endif
    }
    else
        Key_FUNC(Key, state);
}

static void Key_FUNC(KEY_Code_t Key, uint8_t state)
{
    if (state == BUTTON_EVENT_SHORT || state == BUTTON_EVENT_HELD) {
        bool autoScan = gWasFKeyPressed || (state == BUTTON_EVENT_HELD);

        gBeepToPlay           = BEEP_1KHZ_60MS_OPTIONAL;
        HideFKeyIcon();
        gRequestDisplayScreen = DISPLAY_FM;

        switch (Key) {
            case KEY_0:
                ACTION_FM();
                break;

            case KEY_1:
#ifdef K10PRO_PORT
                gEeprom.FM_Band ^= 1u;
                FM_ConfigureChannelState();
                FM_SetFrequency();
#else
                gEeprom.FM_Band++;
                gRequestSaveFM = true;
#endif
                break;

            // case KEY_2:
            //  gEeprom.FM_Space = (gEeprom.FM_Space + 1) % 3;
            //  gRequestSaveFM = true;
            //  break;

            case KEY_3:
                gEeprom.FM_IsMrMode = !gEeprom.FM_IsMrMode;

                if (!FM_ConfigureChannelState()) {
                    FM_SetFrequency();
                    gRequestSaveFM = true;
                }
                else
                    gBeepToPlay = BEEP_500HZ_60MS_DOUBLE_BEEP_OPTIONAL;
                break;

            case KEY_8:
                ACTION_BackLightOnDemand();
                break;

            case KEY_9:
                ACTION_BackLight();
                break;

            case KEY_STAR:
                ACTION_Scan(autoScan);
                break;

            default:
                gBeepToPlay = BEEP_500HZ_60MS_DOUBLE_BEEP_OPTIONAL;
                break;
        }
    }
}

static void Key_EXIT(uint8_t state)
{
    if (gInputBoxIndex) {
        if (state != BUTTON_EVENT_SHORT)
            return;
    } 
    else {
        if (state != BUTTON_EVENT_PRESSED)
            return;
    }

    gBeepToPlay = BEEP_1KHZ_60MS_OPTIONAL;

    if (gFM_ScanState == FM_SCAN_OFF) {
        if (gInputBoxIndex == 0) {
            if (!gAskToSave && !gAskToDelete) {
                ACTION_FM();
                return;
            }

            gAskToSave   = false;
            gAskToDelete = false;
        }
        else {
            gInputBox[--gInputBoxIndex] = 10;
            gKeyInputCountdown = key_input_timeout_500ms;

            if (gInputBoxIndex) {
                if (gInputBoxIndex != 1) {
                    gRequestDisplayScreen = DISPLAY_FM;
                    return;
                }

                if (gInputBox[0] != 0) {
                    gRequestDisplayScreen = DISPLAY_FM;
                    return;
                }
            }
            gInputBoxIndex = 0;
        }

#ifdef ENABLE_VOICE
        gAnotherVoiceID = VOICE_ID_CANCEL;
#endif
    }
    else {
        FM_CancelScan();
#ifdef ENABLE_VOICE
        gAnotherVoiceID = VOICE_ID_SCANNING_STOP;
#endif
    }

    gRequestDisplayScreen = DISPLAY_FM;
}

static void Key_MENU(uint8_t state)
{
    if (state == BUTTON_EVENT_HELD) {
        ACTION_Handle(KEY_MENU, true, true);
        return;
    }
    else if (state != BUTTON_EVENT_SHORT) {
        return;
    }

    gRequestDisplayScreen = DISPLAY_FM;
    gBeepToPlay           = BEEP_1KHZ_60MS_OPTIONAL;

    HideFKeyIcon();

    if (gFM_ScanState == FM_SCAN_OFF) {
        if (gInputBoxIndex) {
            gBeepToPlay = BEEP_500HZ_60MS_DOUBLE_BEEP_OPTIONAL;
            return;
        }

        if (!gEeprom.FM_IsMrMode) {
            if (gAskToSave) {
                gFM_Channels[gFM_ChannelPosition] = gEeprom.FM_FrequencyPlaying;
                gRequestSaveFM = true;
            }
            gAskToSave = !gAskToSave;
        }
        else {
            if (gAskToDelete) {
                gFM_Channels[gEeprom.FM_SelectedChannel] = 0xFFFF;

                FM_ConfigureChannelState();
                FM_SetFrequency();

                gRequestSaveFM = true;
            }
            gAskToDelete = !gAskToDelete;
        }
    }
    else {
        if (gFM_AutoScan || !gFM_FoundFrequency) {
            gBeepToPlay    = BEEP_500HZ_60MS_DOUBLE_BEEP_OPTIONAL;
            gInputBoxIndex = 0;
            return;
        }

        if (gAskToSave) {
            gFM_Channels[gFM_ChannelPosition] = gEeprom.FM_FrequencyPlaying;
            gRequestSaveFM = true;
        }
        gAskToSave = !gAskToSave;
    }
}

static void Key_UP_DOWN(uint8_t state, int8_t Step)
{
    HideFKeyIcon();

    if (state == BUTTON_EVENT_PRESSED) {
        if (gInputBoxIndex) {
            gBeepToPlay = BEEP_500HZ_60MS_DOUBLE_BEEP_OPTIONAL;
            return;
        }

        gBeepToPlay = BEEP_1KHZ_60MS_OPTIONAL;
    } else if (gInputBoxIndex || state!=BUTTON_EVENT_HELD) {
        return;
    }

    if (!gEeprom.SET_NAV) {
        Step = -Step;
    }

    if (gAskToSave) {
        gRequestDisplayScreen = DISPLAY_FM;
        gFM_ChannelPosition   = NUMBER_AddWithWraparound(gFM_ChannelPosition, Step, 0, FM_CHANNELS_MAX - 1);
        return;
    }

    if (gFM_ScanState != FM_SCAN_OFF) {
        if (gFM_AutoScan) {
            gBeepToPlay = BEEP_500HZ_60MS_DOUBLE_BEEP_OPTIONAL;
            return;
        }

        FM_Tune(gEeprom.FM_FrequencyPlaying, Step, false);
        gRequestDisplayScreen = DISPLAY_FM;
        return;
    }

    if (gEeprom.FM_IsMrMode) {
        const uint8_t Channel = FM_FindNextChannel(gEeprom.FM_SelectedChannel + Step, Step);
        if (Channel == 0xFF || gEeprom.FM_SelectedChannel == Channel)
            goto Bail;

        gEeprom.FM_SelectedChannel  = Channel;
        gEeprom.FM_FrequencyPlaying = gFM_Channels[Channel];
    }
    else {
        uint16_t Frequency = gEeprom.FM_SelectedFrequency + Step;

        Frequency = FM_WrapFrequency(Frequency);

        gEeprom.FM_FrequencyPlaying  = Frequency;
        gEeprom.FM_SelectedFrequency = gEeprom.FM_FrequencyPlaying;
    }

    gRequestSaveFM = true;

Bail:
    FM_SetFrequency();

    gRequestDisplayScreen = DISPLAY_FM;
}

#ifdef K10PRO_PORT
static void FM_K10ChangeGroup(uint8_t next, bool start_am)
{
    radio_notice = NULL;
    if (!radio_group) {
        AUDIO_AudioPathOff();
        gEnableSpeaker = false;
        if (!si4732_init()) {
            if (si4732_power_down())
                FM_AudioPathOn();
            radio_notice = "收音芯片未响应";
            gUpdateDisplay = true;
            return;
        }
    }
    const bool saved = FM_K10SaveSelection();
    if (!FM_K10Suspend()) {
        if (radio_group || si4732_power_down())
            FM_Start();
        radio_notice = "收音切换失败";
        gUpdateDisplay = true;
        return;
    }
    radio_group = next;
    bool opened;
    if (next) {
        BK4819_ToggleGpioOut(BK4819_GPIO4_PIN32_VHF_LNA, false);
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
        opened = start_am ? K10_Broadcast_OpenAmGroup(next) : K10_Broadcast_OpenGroup(next);
#else
        (void)start_am;
        opened = K10_Broadcast_OpenGroup(next);
#endif
    } else {
        K10_Broadcast_Shutdown();
        FM_Start();
        opened = gFmRadioMode;
    }
    if (opened && (!K10_MEMORY_WriteConfig(0x12000u, &next, 1) || !saved))
        radio_notice = "波段未保存";
    gUpdateDisplay = true;
    gRequestDisplayScreen = gFmRadioMode ? DISPLAY_FM : DISPLAY_MAIN;
}
#endif

void FM_ProcessKeys(KEY_Code_t Key, bool bKeyPressed, bool bKeyHeld)
{
    uint8_t state = bKeyPressed + 2 * bKeyHeld;

#ifdef K10PRO_PORT
    if (ACTION_SideFunction(Key, bKeyHeld) == ACTION_OPT_FM) {
        ACTION_Handle(Key, bKeyPressed, bKeyHeld);
        return;
    }
    const bool idle = !gInputBoxIndex && !gAskToSave && !gAskToDelete && gFM_ScanState == FM_SCAN_OFF;
    if (Key == KEY_BAND) {
        if (idle && state == BUTTON_EVENT_PRESSED)
            FM_K10ChangeGroup((radio_group + 1u) & 3u, false);
        return;
    }
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    if (Key == KEY_3 && idle && !gWasFKeyPressed && !K10_DecodeSourceIsSi4732()) {
        if (state == BUTTON_EVENT_SHORT) {
            if (!radio_group)
                FM_K10ChangeGroup(3, true);
            else if (K10_Broadcast_Mode() == K10_BC_USB)
                FM_K10ChangeGroup(0, false);
            else if (!K10_Broadcast_NextSideband())
                gBeepToPlay = BEEP_500HZ_60MS_DOUBLE_BEEP_OPTIONAL;
            gUpdateDisplay = true;
            return;
        }
        if (state != BUTTON_EVENT_LONG)
            return;
        state = radio_group ? BUTTON_EVENT_PRESSED : BUTTON_EVENT_SHORT;
    }
#endif
    if (Key == KEY_VFO_MR && !radio_group) {
        if (state == BUTTON_EVENT_PRESSED)
            Key_FUNC(KEY_3, BUTTON_EVENT_SHORT);
        return;
    }
    if (radio_group) {
        if (K10_DecodeSourceIsSi4732()) {
            if (Key == KEY_EXIT && state == BUTTON_EVENT_PRESSED) {
                FM_K10StopDecode();
                gUpdateDisplay = true;
            } else if ((Key == KEY_UP || Key == KEY_DOWN) && state == BUTTON_EVENT_PRESSED) {
                const int direction = Key == KEY_UP ? 1 : -1;
#ifdef K10PRO_FT8
                if (K10_FT8_Active())
                    K10_FT8_SetBin(K10_FT8_Bin() + direction * 4);
                else
#endif
                    (void)K10_Broadcast_SetBfo(K10_Broadcast_Bfo() + direction * 10);
                gUpdateDisplay = true;
            }
            return;
        }
        if (Key == KEY_F) {
            GENERIC_Key_F(bKeyPressed, bKeyHeld);
            return;
        }
        if (gWasFKeyPressed && !gInputBoxIndex && state == BUTTON_EVENT_PRESSED) {
            bool started;
            if (Key == KEY_3)
                started = K10_CW_Start();
#ifdef K10PRO_FT8
            else if (Key == KEY_4)
                started = K10_FT8_Start();
#endif
            else
                started = false;
            HideFKeyIcon();
            if (!started)
                gBeepToPlay = BEEP_500HZ_60MS_DOUBLE_BEEP_OPTIONAL;
            gUpdateDisplay = true;
            return;
        }
        if (state == BUTTON_EVENT_PRESSED) {
            if (Key <= KEY_9 && gInputBoxIndex < 5) {
                INPUTBOX_Append(Key);
                gKeyInputCountdown = key_input_timeout_500ms;
            } else if (Key == KEY_MENU && gInputBoxIndex) {
                unsigned frequency = 0;
                for (unsigned i = 0; i < gInputBoxIndex; ++i)
                    frequency = 10u * frequency + gInputBox[i];
                gInputBoxIndex = 0;
                if (!K10_Broadcast_Tune(frequency))
                    gBeepToPlay = BEEP_500HZ_60MS_DOUBLE_BEEP_OPTIONAL;
            } else if (Key == KEY_EXIT && gInputBoxIndex)
                gInputBoxIndex = 0;
            else if ((Key == KEY_UP || Key == KEY_DOWN) && !gInputBoxIndex)
                K10_Broadcast_Step(Key == KEY_UP ? -1 : 1);
            else if (Key == KEY_VFO_MR)
                (void)K10_Broadcast_ToggleMemory();
            else if (Key == KEY_EXIT)
                ACTION_FM();
            gUpdateDisplay = true;
        }
        return;
    }
#endif

    switch (Key) {
        case KEY_0...KEY_9:
            Key_DIGITS(Key, state);
            break;
        case KEY_STAR:
            Key_FUNC(Key, state);
            break;
        case KEY_MENU:
            Key_MENU(state);
            break;
        case KEY_UP:
        case KEY_DOWN:
            Key_UP_DOWN(state, Key == KEY_UP ? 1 : -1);
            break;
        case KEY_EXIT:
            Key_EXIT(state);
            break;
        case KEY_F:
            GENERIC_Key_F(bKeyPressed, bKeyHeld);
            break;
        case KEY_PTT:
            GENERIC_Key_PTT(bKeyPressed);
            break;
        case KEY_SIDE1:
        case KEY_SIDE2:
            if (state != BUTTON_EVENT_PRESSED) {
                gBeepToPlay = BEEP_500HZ_60MS_DOUBLE_BEEP_OPTIONAL;
                HideFKeyIcon();
            }
            break;
        default:
            break;
    }
}

void FM_Play(void)
{
    if (!FM_CheckFrequencyLock(gEeprom.FM_FrequencyPlaying, BK1080_GetFreqLoLimit(gEeprom.FM_Band))) {
        if (!gFM_AutoScan) {
            gFmPlayCountdown_10ms = 0;
            gFM_FoundFrequency    = true;

            if (!gEeprom.FM_IsMrMode)
                gEeprom.FM_SelectedFrequency = gEeprom.FM_FrequencyPlaying;

            BACKLIGHT_TurnOn();
            FM_AudioPathOn();

            goto Display;
        }

        if (gFM_ChannelPosition < FM_CHANNELS_MAX)
            gFM_Channels[gFM_ChannelPosition++] = gEeprom.FM_FrequencyPlaying;
        
        if (gFM_ChannelPosition >= FM_CHANNELS_MAX) {
            FM_PlayAndUpdate();

            goto Display;
        }
    }

    if (gFM_AutoScan && gEeprom.FM_FrequencyPlaying >= BK1080_GetFreqHiLimit(gEeprom.FM_Band))
        FM_PlayAndUpdate();
    else
        FM_Tune(gEeprom.FM_FrequencyPlaying, gFM_ScanState, false);

Display:
    GUI_SelectNextDisplay(DISPLAY_FM);
}

#if defined(K10PRO_PORT) && defined(ENABLE_FEAT_F4HWN_OVERLAY_APPS)
static void fm_start(bool direct_fm)
#else
void FM_Start(void)
#endif
{
#ifdef K10PRO_PORT
    const bool resume = gFmRadioMode;
    if (!resume) {
        uint8_t priority, group = 0;
        radio_notice = NULL;
        PY25Q16_ReadBuffer(0x13020u, &priority, 1);
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
        if (!direct_fm)
#endif
            PY25Q16_ReadBuffer(0x12000u, &group, 1);
        radio_only = priority != 0;
        radio_group = group <= 3u ? group : 0;
        FM_K10Load();
    }
#endif
    gDualWatchActive          = false;
    gFmRadioMode              = true;
    gFM_ScanState             = FM_SCAN_OFF;
    gFM_RestoreCountdown_10ms = 0;

#ifdef K10PRO_PORT
    AUDIO_AudioPathOff();
    gEnableSpeaker = false;
    if (radio_group) {
        BK4819_ToggleGpioOut(BK4819_GPIO4_PIN32_VHF_LNA, false);
        if (resume) {
            (void)K10_Broadcast_Resume();
            gUpdateStatus = true;
            return;
        }
        if (K10_Broadcast_OpenGroup(radio_group)) {
            gUpdateStatus = true;
            return;
        }
        K10_Broadcast_Shutdown();
        radio_group = 0;
    }
#endif
    BK1080_Init(gEeprom.FM_FrequencyPlaying, gEeprom.FM_Band/*, gEeprom.FM_Space*/);
#ifdef K10PRO_PORT
    if (!BK1080_K10Active()) {
        FM_TurnOff();
        GUI_SelectNextDisplay(DISPLAY_MAIN);
        return;
    }
#endif
    // Disable UHF LNA, enable VHF LNA
    BK4819_PickRXFilterPathBasedOnFrequency(10320000); // 103.2 MHz < 280 MHz

    FM_AudioPathOn();

    gUpdateStatus        = true;

    #ifdef ENABLE_FEAT_F4HWN_RESUME_STATE
        gEeprom.CURRENT_STATE = 3;
        SETTINGS_WriteCurrentState();
    #endif
}

#if defined(K10PRO_PORT) && defined(ENABLE_FEAT_F4HWN_OVERLAY_APPS)
void FM_Start(void) { fm_start(false); }
void FM_StartBroadcast(void) { fm_start(true); }
#endif

#ifdef K10PRO_PORT
unsigned FM_K10Group(void)
{
    return radio_group;
}

const char *FM_K10Notice(void)
{
    return radio_notice;
}

bool FM_K10RadioOnly(void)
{
    return gFmRadioMode && radio_only;
}

bool FM_K10Suspend(void)
{
    AUDIO_AudioPathOff();
    gEnableSpeaker = false;
    if (!radio_group)
        return BK1080_K10PowerDown();
    if (!K10_Broadcast_Pause())
        return false;
    FM_K10StopDecode();
    return true;
}

void FM_K10StopDecode(void)
{
    if (!K10_DecodeSourceIsSi4732())
        return;
    K10_CW_Stop();
#ifdef K10PRO_FT8
    K10_FT8_Stop();
#endif
}

bool FM_K10SaveSelection(void)
{
    if (radio_group)
        return K10_Broadcast_SaveSelection();
    return (gFM_ScanState != FM_SCAN_OFF && gFM_AutoScan) || K10_Broadcast_SaveFM();
}
#endif
#endif

#endif
