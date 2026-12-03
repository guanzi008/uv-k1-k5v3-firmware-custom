/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_alarm.h"

#include "app/chFrScanner.h"
#include "app/fm.h"
#include "app/scanner.h"
#include "audio.h"
#include "driver/bk4819.h"
#include "driver/gpio.h"
#include "driver/py25q16.h"
#include "functions.h"
#include "k10_broadcast.h"
#include "k10_rx.h"
#include "misc.h"
#include "scheduler.h"
#include "ui/inputbox.h"
#include "ui/ui.h"
#ifdef K10PRO_TX
#include "k10_tx.h"
#include "k10_tx_signals.h"
#endif

enum { IDLE, LOCAL_START, LOCAL_RAMP, LOCAL, RF_RAMP, RF, TAIL, LISTEN };
static uint8_t phase, pitch;
static KEY_Code_t starting_key, consumed_key = KEY_INVALID;
static uint32_t next;
#ifdef K10PRO_TX
static bool alternate;
static uint16_t steps;
static uint32_t started, duration;
#endif

bool K10_AlarmActive(void) { return phase != IDLE; }

static void stop_alarm(void)
{
    phase = IDLE;
    gSchedulePowerSave = false;
    gBatterySaveCountdown_10ms = battery_save_count_10ms;
    AUDIO_AudioPathOff();
#ifdef K10PRO_TX
    if (K10_TX_Active())
        K10_TX_Stop();
    else
#endif
        RADIO_SetupRegisters(true);
    gUpdateDisplay = true;
}

bool K10_AlarmKey(KEY_Code_t key, bool pressed)
{
    if (key == consumed_key) {
        if (!pressed)
            consumed_key = KEY_INVALID;
        return true;
    }
    if (!K10_AlarmActive())
        return false;
    if (pressed) {
        consumed_key = key;
        stop_alarm();
    }
    return true;
}

static void set_pitch(void)
{
    BK4819_WriteRegister(BK4819_REG_71, (500u + 25u * pitch) * 258111u / 25000u);
}

static bool local_tone(void)
{
    BK4819_WriteRegister(BK4819_REG_50, 0xbb18);
    BK4819_WriteRegister(BK4819_REG_47, 0x6342);
    BK4819_WriteRegister(BK4819_REG_70, 0xe000);
    BK4819_WriteRegister(BK4819_REG_30, 0);
    if (!BK4819_K10StartLocalTone())
        return false;
    set_pitch();
    AUDIO_AudioPathOn();
    return true;
}

#ifdef K10PRO_TX
static bool start_rf(uint32_t now)
{
    if (!K10_TX_StartAlarm())
        return false;
    pitch = 0;
    K10_TXSignals_Alarm();
    phase = RF_RAMP;
    next = now + 6u;
    return true;
}
#endif

void K10_AlarmStart(void)
{
    if (K10_AlarmActive() || GPIO_IsPttPressed() || gPttIsPressed || gReducedService ||
        gScreenToDisplay != DISPLAY_MAIN || gMonitor || gInputBoxIndex ||
        gScanStateDir != SCAN_OFF || gCssBackgroundScan || SCANNER_IsScanning() ||
        K10_Broadcast_Active()
#ifdef ENABLE_FMRADIO_EMBEDDED
        || gFmRadioMode
#endif
    )
        return;
    uint8_t policy;
    PY25Q16_ReadBuffer(0x13018u, &policy, 1);
    const uint32_t now = SCHEDULER_GetTick10ms();
    starting_key = KEYBOARD_Poll();
    pitch = 0;
#ifdef K10PRO_TX
    alternate = policy == 1;
    if (alternate) {
        uint8_t minutes;
        PY25Q16_ReadBuffer(0x13002u, &minutes, 1);
        started = now;
        duration = 6000u * (minutes <= 10 ? minutes : 1);
        steps = 0;
        if (start_rf(now))
            return;
        gBeepToPlay = BEEP_500HZ_60MS_DOUBLE_BEEP_OPTIONAL;
        return;
    }
#else
    if (policy == 1)
        return;
#endif
    AUDIO_AudioPathOff();
    gEnableSpeaker = false;
    K10_RX_Stop();
    FUNCTION_Select(FUNCTION_FOREGROUND);
    phase = LOCAL_START;
    next = now + 2u;
    gUpdateDisplay = true;
}

void K10_AlarmTick(void)
{
    if (!K10_AlarmActive())
        return;
    const KEY_Code_t key = GPIO_IsPttPressed() ? KEY_PTT : KEYBOARD_Poll();
    if (key != starting_key) {
        starting_key = KEY_INVALID;
        if (key != KEY_INVALID) {
            (void)K10_AlarmKey(key, true);
            return;
        }
    }
    const uint32_t now = SCHEDULER_GetTick10ms();
#ifdef K10PRO_TX
    if ((alternate && duration && now - started >= duration) ||
        ((phase == RF || phase == RF_RAMP || phase == TAIL) && !K10_TX_Active())) {
        stop_alarm();
        return;
    }
#endif
    if ((int32_t)(now - next) < 0)
        return;
    next = now + 1u;
    switch (phase) {
        case LOCAL_START:
            if (!local_tone()) {
                stop_alarm();
                return;
            }
            phase = LOCAL_RAMP;
            next = now + 7u;
            return;
        case LOCAL_RAMP:
#ifdef K10PRO_TX
        case RF_RAMP:
#endif
            BK4819_WriteRegister(BK4819_REG_50, 0x3b18);
#ifdef K10PRO_TX
            if (phase == RF_RAMP) {
                AUDIO_AudioPathOn();
                phase = RF;
                next = now + 3u;
                return;
            }
#endif
            phase = LOCAL;
            return;
#ifdef K10PRO_TX
        case TAIL:
            if (K10_TXSignals_Poll(now, false))
                return;
            K10_TX_Stop();
            K10_RX_Stop();
            if (!local_tone()) {
                stop_alarm();
                return;
            }
            BK4819_WriteRegister(BK4819_REG_50, 0x3b18);
            phase = LOCAL;
            next = now + 3u;
            return;
        case LISTEN:
            if (!start_rf(now))
                stop_alarm();
            return;
#endif
        default:
            break;
    }
    pitch = pitch == 40u ? 0 : pitch + 1u;
    set_pitch();
#ifdef K10PRO_TX
    if (alternate && ++steps == 512u) {
        steps = 0;
        if (phase == RF) {
            K10_TXSignals_AlarmTail(now);
            phase = TAIL;
        } else {
            RADIO_SetupRegisters(true);
            phase = LISTEN;
            next = now + 2u;
        }
    }
#endif
}
