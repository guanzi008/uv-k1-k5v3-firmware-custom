/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_weather.h"

#include "app/app.h"
#include "app/chFrScanner.h"
#include "app/dtmf.h"
#include "app/fm.h"
#include "app/scanner.h"
#include "functions.h"
#include "k10_rx.h"
#include "misc.h"
#include "scheduler.h"
#include "settings.h"
#include "ui/inputbox.h"
#include "ui/ui.h"

static struct {
    uint32_t hop, deadline;
    uint16_t channel;
    uint8_t state;
} weather;

enum { IDLE, SEARCH, CARRIER, ALERT, ORDINARY_CARRIER, ORDINARY_RECEIVE };

void K10_WeatherReset(void)
{
    weather.state = IDLE;
}

uint16_t K10_WeatherChannel(unsigned side)
{
    const uint16_t channel = gEeprom.ScreenChannel[side];
    return weather.state != IDLE && side == gEeprom.RX_VFO && IS_NOAA_CHANNEL(channel)
           ? weather.channel : channel;
}

bool K10_WeatherAlert(void)
{
    return weather.state == ALERT;
}

static unsigned reply_delay(void)
{
    return gEeprom.DUAL_WATCH == DUAL_WATCH_OFF ? 500u : 100u * gEeprom.NOAA_REPLY_SECONDS;
}

static void finish_alert(uint32_t now)
{
    weather.state = SEARCH;
    weather.hop = now + reply_delay();
    RADIO_SetupRegisters(false);
    FUNCTION_Select(FUNCTION_FOREGROUND);
    gUpdateDisplay = true;
}

bool K10_WeatherAcknowledge(void)
{
    if (!K10_WeatherAlert())
        return false;
    finish_alert(SCHEDULER_GetTick10ms());
    return true;
}

enum K10_WeatherMode K10_WeatherPoll(void)
{
    const bool dual = gEeprom.DUAL_WATCH != DUAL_WATCH_OFF;
    unsigned sides = IS_NOAA_CHANNEL(gEeprom.ScreenChannel[0]) |
                     IS_NOAA_CHANNEL(gEeprom.ScreenChannel[1]) << 1;
    if (!dual)
        sides &= 1u << gEeprom.TX_VFO;
    const bool enabled = gEeprom.NOAA_AUTO_SCAN && sides;
    const bool scanning = gScanStateDir != SCAN_OFF || gCssBackgroundScan || SCANNER_IsScanning();
    const bool editing = gScreenToDisplay == DISPLAY_MENU || gInputBoxIndex || gDTMF_InputMode;
    if (!enabled || scanning || gMonitor || gPttIsPressed || editing || gScreenToDisplay != DISPLAY_MAIN
#ifdef ENABLE_FMRADIO_EMBEDDED
        || gFmRadioMode
#endif
    ) {
        if (weather.state != IDLE) {
            K10_WeatherReset();
            if (!scanning && editing &&
                (!gEnableSpeaker || IS_NOAA_CHANNEL(gRxVfo->CHANNEL_SAVE))) {
                RADIO_SelectVfos();
                RADIO_SetupRegisters(true);
            }
            gUpdateDisplay = true;
        }
        if (enabled && editing && !scanning && !gMonitor)
            return IS_NOAA_CHANNEL(gRxVfo->CHANNEL_SAVE) ? K10_WEATHER_RECEIVE : K10_WEATHER_WATCH;
        return K10_WEATHER_OFF;
    }

    const uint32_t now = SCHEDULER_GetTick10ms();
    if (weather.state == IDLE) {
        if (gCurrentFunction == FUNCTION_POWER_SAVE) {
            RADIO_SelectVfos();
            RADIO_SetupRegisters(true);
        }
        weather.channel = gEeprom.ScreenChannel[(sides & 1u) ? 0u : 1u];
        weather.hop = now + (dual ? 1u : 50u);
        weather.state = SEARCH;
    }

    const bool tuned_weather = (sides & (1u << gEeprom.RX_VFO)) != 0;
    const bool carrier = K10_RX_CarrierPresent();
    if (weather.state == ALERT) {
        if ((int32_t)(now - weather.deadline) >= 0 || !K10_RX_IsTuned())
            finish_alert(now);
        return K10_WEATHER_RECEIVE;
    }

    if (tuned_weather) {
        if (!carrier) {
            weather.state = SEARCH;
        } else {
            if (weather.state != CARRIER) {
                weather.state = CARRIER;
                weather.deadline = now + 30u;
                weather.hop = dual ? now + 100u : weather.deadline;
            }
            if ((int32_t)(now - weather.deadline) >= 0) {
                gEeprom.ScreenChannel[gEeprom.RX_VFO] = weather.channel;
                RADIO_ConfigureChannel(gEeprom.RX_VFO, VFO_CONFIGURE_RELOAD);
                APP_StartListening(FUNCTION_RECEIVE);
                if (gEnableSpeaker) {
                    weather.state = ALERT;
                    weather.deadline = now + 19000u;
                    gUpdateDisplay = true;
                }
            }
            return K10_WEATHER_RECEIVE;
        }
    } else if (gCurrentFunction == FUNCTION_RECEIVE && g_SquelchLost) {
        weather.state = ORDINARY_RECEIVE;
        return K10_WEATHER_WATCH;
    } else if (weather.state == ORDINARY_RECEIVE) {
        weather.state = SEARCH;
        weather.hop = now + reply_delay();
    } else if (carrier && weather.state == SEARCH) {
        weather.state = ORDINARY_CARRIER;
        weather.hop = now + 100u;
    }

    if ((int32_t)(now - weather.hop) >= 0) {
        if (dual) {
            gEeprom.RX_VFO = sides == 3u ? 0 : gEeprom.RX_VFO ^ 1u;
            gRxVfo = &gEeprom.VfoInfo[gEeprom.RX_VFO];
        }
        if (sides & (1u << gEeprom.RX_VFO)) {
            weather.channel = weather.channel == NOAA_CHANNEL_LAST ? NOAA_CHANNEL_FIRST : weather.channel + 1u;
        }
        RADIO_SetupRegisters(false);
        weather.hop = now + 10u;
        weather.state = SEARCH;
        gUpdateDisplay = true;
    }
    return tuned_weather ? K10_WEATHER_RECEIVE : K10_WEATHER_WATCH;
}
