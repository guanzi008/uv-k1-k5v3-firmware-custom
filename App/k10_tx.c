/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_tx.h"

#include <string.h>

#include "app/chFrScanner.h"
#include "app/dtmf.h"
#include "app/scanner.h"
#include "audio.h"
#include "board.h"
#include "driver/gpio.h"
#include "driver/keyboard.h"
#include "driver/py25q16.h"
#include "functions.h"
#include "k10_aprs_tx.h"
#include "k10_audio.h"
#include "k10_bluetooth.h"
#include "k10_broadcast.h"
#include "k10_channels.h"
#include "k10_cps.h"
#ifdef K10PRO_FT8
#include "k10_ft8.h"
#endif
#include "k10_memory.h"
#include "k10_rx.h"
#include "k10_signaling.h"
#include "k10_tx_signals.h"
#include "misc.h"
#include "scheduler.h"
#include "ui/menu.h"
#include "ui/ui.h"
#ifdef K10PRO_APRS_REPLY
#include "k10_aprs.h"
#include "k10_aprs_reply.h"
#endif
#ifdef ENABLE_USB
#include "usb/usb_config.h"
#endif

enum {
    PTT_DEBOUNCE_TICKS = 5,
    BATTERY_RECHECK_TICKS = 50,
    VOX_RISE = 0x10,
    VOX_FALL = 0x20,
    VOX_MIN_TICKS = 20,
    VOX_HANG_TICKS = 100,
    TX_END_LIMIT_TICKS = 3000,
    TX_REPLY_LIMIT_TICKS = 2100,
    TX_PACKET_LIMIT_TICKS = 800,
};

enum source { TX_NONE, TX_PTT, TX_VOX, TX_REPLY, TX_REPLY_WAIT, TX_END, TX_APRS, TX_ALARM };

static struct {
    bool raw, ready, pressed, used;
    uint8_t samples;
} ptt;

static struct {
    struct BK4819_K10TxProfile rf;
    enum source owner;
    bool reply;
#ifdef K10PRO_CPS_APRS
    bool usb_packet;
    uint32_t usb_generation;
#endif
    uint16_t low_battery, high_battery;
    uint32_t start, duration, next_battery, ending_at;
} tx;

#ifdef ENABLE_VOX
static struct {
    bool armed, open, blocked;
    uint16_t attack, release;
    uint32_t rise, last_voice;
} vox;
#endif

bool K10_TX_PttEdge(bool raw)
{
    if (raw != ptt.raw) {
        ptt.raw = raw;
        ptt.samples = 0;
    }
    if (ptt.samples == PTT_DEBOUNCE_TICKS || ++ptt.samples != PTT_DEBOUNCE_TICKS)
        return false;
    if (!raw) {
        ptt.ready = true;
        ptt.used = false;
    } else if (!ptt.ready) {
        return false;
    } else {
        ptt.ready = false;
    }
    const bool edge = ptt.pressed != raw;
    ptt.pressed = raw;
    return edge;
}

static bool controls_available(uint8_t menu)
{
    const bool in_packet_menu = gScreenToDisplay == DISPLAY_MENU &&
        ((menu == MENU_K10_APRS_SEND && gIsInSubMenu)
#ifdef K10PRO_APRS_REPLY
        || (menu == MENU_K10_APRS && K10_APRS_Monitor())
#endif
        ) && UI_MENU_GetCurrentMenuId() == menu;
#ifdef K10PRO_APRS_REPLY
    const bool audio_busy = K10_Audio_Active() && (menu != MENU_K10_APRS || !K10_APRS_Capturing());
#else
    const bool audio_busy = K10_Audio_Active();
#endif
    if (gReducedService || BOARD_PowerSenseResetPending() || SerialConfigInProgress() ||
#ifdef K10PRO_FT8
        K10_FT8_Active() ||
#endif
        gMonitor || (gScreenToDisplay != DISPLAY_MAIN && !in_packet_menu) || gScanStateDir != SCAN_OFF ||
        gCssBackgroundScan || SCANNER_IsScanning() || audio_busy ||
        K10_Broadcast_Active() || K10_Bluetooth_HasInput())
        return false;
#ifdef ENABLE_USB
#ifdef K10PRO_CPS_APRS
    if (tx.usb_packet ? (!cdc_acm_k10_open || cdc_acm_k10_generation != tx.usb_generation)
                      : K10_CPS_UsbHasInput())
#else
    if (K10_CPS_UsbHasInput())
#endif
        return false;
#endif
#ifdef ENABLE_DTMF_CALLING
    if (gSetting_KILLED)
        return false;
#endif
    return true;
}

static bool still_requested(void)
{
    return GPIO_IsPttPressed() == (tx.owner == TX_PTT) &&
           controls_available(tx.owner == TX_APRS ? K10_APRS_TxMenu() : UINT8_MAX);
}

static bool output_frequency(const VFO_Info_t *vfo, uint32_t *frequency)
{
    const uint32_t base = vfo->freq_config_RX.Frequency;
    const unsigned band = K10_CHANNEL_StockBand(base);
    if (band >= BAND_N_ELEM)
        return false;
    *frequency = base;
    if (vfo->FrequencyReverse || band == BAND2_108MHz || !vfo->TX_OFFSET_FREQUENCY_DIRECTION)
        return true;

    uint32_t offset = vfo->TX_OFFSET_FREQUENCY;
    if (offset > 99999999u || vfo->TX_OFFSET_FREQUENCY_DIRECTION > TX_OFFSET_FREQUENCY_DIRECTION_SUB)
        return false;
    if (IS_FREQ_CHANNEL(vfo->CHANNEL_SAVE)) {
        if (vfo->StepFrequency == 833u) {
            const unsigned rest = offset % 2500u;
            offset = offset - rest + (rest == 2499u ? 2500u : rest / 833u * 833u);
        } else if (vfo->StepFrequency) {
            offset -= offset % vfo->StepFrequency;
        }
    }
    const int32_t other = (int32_t)base + (vfo->TX_OFFSET_FREQUENCY_DIRECTION == TX_OFFSET_FREQUENCY_DIRECTION_ADD
                                             ? (int32_t)offset : -(int32_t)offset);
    if (other < 0)
        return false;
    *frequency = other;
    return true;
}

static uint16_t pa_word(uint32_t frequency, uint32_t lower, uint32_t upper, unsigned power)
{
    static const uint32_t centers[] = {5000000, 12200000, 14600000, 26200000, 37500000, 43500000, 52500000};
    const unsigned band = K10_CHANNEL_StockBand(frequency);
    uint8_t calibration[10];
    PY25Q16_ReadBuffer(0x200a8u + 16u * band, calibration, sizeof(calibration));
    const uint8_t *points = calibration + 3u * power;
    for (unsigned i = 0; i < 3; ++i)
        if (!points[i] || points[i] == UINT8_MAX)
            return 0;
    if (calibration[9] > 63)
        return 0;
    const uint32_t center = centers[band];
    const bool first = frequency <= center;
    const uint32_t start = first ? lower : center;
    const uint32_t end = first ? center : upper;
    const unsigned first_point = points[first ? 0 : 1], last_point = points[first ? 1 : 2];
    const unsigned difference = first_point <= last_point ? last_point - first_point : first_point - last_point;
    const unsigned change = difference * (frequency - start) / (end - start);
    const unsigned bias = first_point <= last_point ? first_point + change : first_point - change;
    return (uint16_t)bias << 8 | 0x80u | calibration[9];
}

static VfoState_t check_battery(void)
{
    uint16_t sample;
    if (!BOARD_K10_ReadBattery(&sample))
        return VFO_STATE_TX_DISABLE;
    if (sample <= tx.low_battery)
        return VFO_STATE_BAT_LOW;
    if (sample > tx.high_battery)
        return VFO_STATE_VOLTAGE_HIGH;
    return VFO_STATE_NORMAL;
}

static void set_tone(uint32_t tone)
{
    const unsigned type = tone >> 24;
    uint32_t value = tone & 0xffffffu;
    if (!type) {
        BK4819_WriteRegister(BK4819_REG_51, 0);
        return;
    }
    if (type == CODE_TYPE_CONTINUOUS_TONE) {
        BK4819_WriteRegister(BK4819_REG_51, 0x9040);
        BK4819_WriteRegister(BK4819_REG_07, value * 2065u / 1000u);
        return;
    }
    if (type <= CODE_TYPE_REVERSE_DIGITAL) {
        value = DCS_GetGolayCodeWordForValue(type, value) ^ 0x7fffffu;
    } else {
        value ^= type == K10_TONE_RAW24 ? 0xffffffu : 0x7fffffu;
    }
    BK4819_WriteRegister(BK4819_REG_51, type == K10_TONE_RAW24 ? 0x8820 : 0x8020);
    BK4819_WriteRegister(BK4819_REG_07, 0x0ad7);
    BK4819_WriteRegister(BK4819_REG_08, value & 0xfffu);
    BK4819_WriteRegister(BK4819_REG_08, 0x8000u | (value >> 12));
}

static bool aprs_preset(unsigned index, struct BK4819_K10TxProfile *rf, unsigned *power, uint32_t *tone)
{
    if (index < 1 || index > 8)
        return false;
    uint8_t settings[11];
    uint32_t value;
    PY25Q16_ReadBuffer(0x1e0a8u + 4u * (index - 1u), &rf->frequency, sizeof(rf->frequency));
    PY25Q16_ReadBuffer(0x1e009u, settings, sizeof(settings));
    rf->narrow = settings[0] == 1;
    *power = settings[2] == 0 ? 0 : 1;
    memcpy(&value, settings + 7, sizeof(value));
    *tone = K10_CHANNEL_StockTone(settings[1], value);
    return !settings[1] || *tone;
}

#ifdef ENABLE_VOX
static uint16_t set_vox_profile(void)
{
    const uint16_t reg31 = BK4819_ReadRegister(BK4819_REG_31);
    if (reg31 == UINT16_MAX)
        return 0;
    BK4819_WriteRegister(BK4819_REG_46, 0x6000u | vox.attack);
    BK4819_WriteRegister(BK4819_REG_79, 0x1800u | vox.release);
    BK4819_WriteRegister(BK4819_REG_7A, 0x289a);
    BK4819_WriteRegister(BK4819_REG_31, reg31 | 4u);
    return VOX_RISE | VOX_FALL;
}

uint16_t K10_TX_ArmVox(ModulationMode_t mode)
{
    vox.open = vox.armed = false;
    if (mode != MODULATION_FM || !gEeprom.VOX_SWITCH)
        return 0;
    uint8_t inhibit;
    PY25Q16_ReadBuffer(0x19002u, &inhibit, 1);
    if (inhibit == 1 || inhibit == UINT8_MAX)
        return 0;
    const unsigned offset = 2u * (gEeprom.VOX_LEVEL <= 9 ? gEeprom.VOX_LEVEL : 5);
    PY25Q16_ReadBuffer(0x20128u + offset, &vox.attack, sizeof(vox.attack));
    PY25Q16_ReadBuffer(0x20140u + offset, &vox.release, sizeof(vox.release));
    if (!vox.release || vox.attack > 0x7ffu || vox.attack < vox.release)
        return 0;
    const uint16_t mask = set_vox_profile();
    vox.armed = mask != 0;
    return mask;
}

void K10_TX_VoxEvents(uint16_t events)
{
    if (!vox.armed)
        return;
    if (events & VOX_RISE) {
        vox.rise = SCHEDULER_GetTick10ms();
        vox.open = true;
    }
    if (events & VOX_FALL)
        vox.open = vox.blocked = false;
}

bool K10_TX_VoxListening(void)
{
    return vox.armed && vox.open && !vox.blocked;
}
#endif

static VfoState_t start(enum source owner, const char *dial)
{
    const bool packet = owner == TX_APRS;
    const uint8_t menu = packet ? K10_APRS_TxMenu() : UINT8_MAX;
    if (K10_TX_Active() || !controls_available(menu) ||
        !K10_RX_Ready() || !K10_MEMORY_TransmitReady())
        return VFO_STATE_TX_DISABLE;

    const VFO_Info_t *vfo = gTxVfo;
    const bool cw = vfo->Modulation == MODULATION_CW;
    const bool reply = owner == TX_REPLY;
    if (vfo->Modulation != MODULATION_FM && (!cw || owner != TX_PTT))
        return VFO_STATE_TX_DISABLE;
    const bool carrier = K10_RX_CarrierPresent();
    if ((vfo->BUSY_CHANNEL_LOCK && (carrier || gRxVfo != vfo)) ||
        (carrier && (owner != TX_PTT || gRxVfo != vfo)))
        return VFO_STATE_BUSY;

    uint8_t raw[K10_CHANNEL_RECORD_BYTES];
    if (!K10_CHANNEL_ReadRecord(vfo->CHANNEL_SAVE, gEeprom.TX_VFO, raw))
        return VFO_STATE_TX_DISABLE;
    uint32_t stored_frequency;
    memcpy(&stored_frequency, raw, sizeof(stored_frequency));
    if (IS_MR_CHANNEL(vfo->CHANNEL_SAVE) && stored_frequency != vfo->freq_config_RX.Frequency)
        return VFO_STATE_TX_DISABLE;

    struct BK4819_K10TxProfile rf = {
        .narrow = vfo->CHANNEL_BANDWIDTH == BANDWIDTH_NARROW,
        .mic_muted = cw || reply || packet || owner == TX_ALARM,
    };
    unsigned power = K10_CHANNEL_PowerLevel(vfo->OUTPUT_POWER);
    uint32_t tone = cw ? 0 : K10_CHANNEL_Tone(vfo->pTX);
    if (packet && raw[9] != 0 && raw[9] != UINT8_MAX) {
        if (!aprs_preset(raw[9], &rf, &power, &tone))
            return VFO_STATE_TX_DISABLE;
    } else {
        if (!output_frequency(vfo, &rf.frequency))
            return VFO_STATE_TX_DISABLE;
        const uint8_t tone_slot = vfo->FrequencyReverse ? 0x0a : 0x0b;
        uint32_t stored_tone;
        memcpy(&stored_tone, raw + (vfo->FrequencyReverse ? 0x28 : 0x2c), sizeof(stored_tone));
        if (!cw && raw[tone_slot] && !K10_CHANNEL_StockTone(raw[tone_slot], stored_tone))
            return VFO_STATE_TX_DISABLE;
    }

    uint32_t lower, upper;
    if (TX_freq_check(rf.frequency) || !K10_CHANNEL_TxLimits(rf.frequency, &lower, &upper))
        return VFO_STATE_TX_DISABLE;
    rf.pa = pa_word(rf.frequency, lower, upper, power);
    if (!rf.pa)
        return VFO_STATE_TX_DISABLE;

    uint16_t battery[6];
    PY25Q16_ReadBuffer(0x20118u, battery, sizeof(battery));
    tx.low_battery = battery[0];
    tx.high_battery = battery[5];
    if (!tx.low_battery || tx.high_battery > 4095 || tx.high_battery <= tx.low_battery)
        return VFO_STATE_TX_DISABLE;
    const VfoState_t battery_state = check_battery();
    if (battery_state != VFO_STATE_NORMAL)
        return battery_state;

    uint8_t setting[8];
    PY25Q16_ReadBuffer(0x13000u, setting, sizeof(setting));
    const unsigned mic = setting[7] <= 4 ? setting[7] : 2;
    PY25Q16_ReadBuffer(0x20158u + mic, &rf.mic_gain, 1);
    if (rf.mic_gain > 31)
        rf.mic_gain = 15;
    tx.duration = 6000u * (setting[2] <= 10 ? setting[2] : 1);
    if (packet)
        tx.duration = TX_PACKET_LIMIT_TICKS;
    else if (reply && (!tx.duration || tx.duration > TX_REPLY_LIMIT_TICKS))
        tx.duration = TX_REPLY_LIMIT_TICKS;
    uint8_t scrambler = 0;
    if (!cw && raw[0x0f] && raw[0x0f] <= 10) {
        uint8_t policy;
        PY25Q16_ReadBuffer(0x19003u, &policy, 1);
        if (policy)
            scrambler = raw[0x0f];
    }
    if (!packet)
        K10_TXSignals_Prepare((vfo->StockSignaling & K10_SIGNAL_FIVE) != 0,
                             owner == TX_ALARM ? 0 : vfo->DTMF_PTT_ID_TX_MODE, scrambler,
                             cw, tone, rf.frequency != vfo->pRX->Frequency, owner == TX_PTT, reply, dial);

#ifdef K10PRO_APRS_REPLY
    if (menu != MENU_K10_APRS)
        K10_APRS_CancelReply();
#endif
    tx.reply = reply;
    tx.owner = owner;
    if (!still_requested()) {
        tx.owner = TX_NONE;
        return VFO_STATE_TX_DISABLE;
    }
    AUDIO_AudioPathOff();
    gEnableSpeaker = false;
    K10_RX_Stop();
    if (!BK4819_K10TxStart(&rf, still_requested))
        goto restore;
    set_tone(tone);

#ifdef ENABLE_VOX
    if (owner == TX_VOX) {
        uint16_t mask = set_vox_profile();
        if (!mask)
            goto restore;
        BK4819_WriteRegister(BK4819_REG_3F, mask);
        vox.last_voice = SCHEDULER_GetTick10ms();
    }
#endif
    if (!still_requested())
        goto restore;
    tx.rf = rf;
    tx.start = SCHEDULER_GetTick10ms();
    tx.next_battery = tx.start + BATTERY_RECHECK_TICKS;
    if (packet)
        K10_APRS_BeginPacket(tx.start);
    else if (owner != TX_ALARM)
        K10_TXSignals_Begin(tx.start);
    gTxTimerCountdown_500ms = tx.duration / 50u;
    gTxTimeoutReached = false;
    gCurrentVfo = gTxVfo;
    g_SquelchLost = false;
    RADIO_SetVfoState(VFO_STATE_NORMAL);
    FUNCTION_Select(FUNCTION_TRANSMIT);
    return VFO_STATE_NORMAL;

restore:
    K10_TX_Shutdown();
    RADIO_SetupRegisters(true);
    K10_SIGNAL_KeepCall(false);
    return VFO_STATE_TX_DISABLE;
}

void K10_TX_StartPtt(void)
{
    if (!ptt.pressed || ptt.used)
        return;
    ptt.used = true;
    const char *dial = gDTMF_ReplyState == DTMF_REPLY_ANI ? gDTMF_String : NULL;
    gDTMF_ReplyState = DTMF_REPLY_NONE;
    const VfoState_t status = start(TX_PTT, dial);
    if (status != VFO_STATE_NORMAL)
        RADIO_SetVfoState(status);
}

bool K10_TX_StartAlarm(void)
{
    return ptt.ready && start(TX_ALARM, NULL) == VFO_STATE_NORMAL;
}

static bool packet_available(uint8_t menu)
{
    return !K10_TX_Active() && ptt.ready && !GPIO_IsPttPressed() &&
           controls_available(menu) && !K10_RX_CarrierPresent();
}

static bool start_packet(void)
{
    const VfoState_t status = start(TX_APRS, NULL);
    if (status == VFO_STATE_NORMAL)
        return true;
    K10_APRS_StopPacket();
    RADIO_SetVfoState(status);
    return false;
}

static bool send_beacon(uint32_t now, bool automatic)
{
    return packet_available(UINT8_MAX) && K10_APRS_PrepareBeacon(now, automatic) && start_packet();
}

bool K10_TX_SendBeacon(void)
{
    return send_beacon(SCHEDULER_GetTick10ms(), false);
}

bool K10_TX_SendMessage(const char *recipient, const char *text)
{
    return packet_available(MENU_K10_APRS_SEND) &&
           K10_APRS_PrepareMessage(recipient, text, false) && start_packet();
}

#ifdef K10PRO_CPS_APRS
bool K10_TX_SendCpsPacket(const uint8_t *packet, unsigned length)
{
    if (K10_TX_Active() || !cdc_acm_k10_open)
        return false;
    tx.usb_packet = true;
    tx.usb_generation = cdc_acm_k10_generation;
    if (packet_available(UINT8_MAX) && K10_APRS_PrepareCpsPacket(packet, length) && start_packet())
        return true;
    tx.usb_packet = false;
    return false;
}
#endif

#ifdef K10PRO_APRS_REPLY
bool K10_TX_AprsReplyAllowed(void)
{
    return !K10_TX_Active() && ptt.ready && !GPIO_IsPttPressed() && gRxVfo == gTxVfo &&
#ifdef ENABLE_VOX
           !K10_TX_VoxListening() &&
#endif
           controls_available(MENU_K10_APRS);
}

bool K10_TX_SendAprsReply(const char *recipient, const char *text)
{
    return K10_TX_AprsReplyAllowed() && !K10_RX_CarrierPresent() && !K10_Audio_Active() &&
           KEYBOARD_Poll() == KEY_INVALID &&
           K10_APRS_PrepareMessage(recipient, text, true) && start_packet();
}

bool K10_TX_RetryMessage(void)
{
    unsigned length;
    const uint8_t *frame = K10_APRS_DeliveryFrame(&length);
    if (!frame)
        return false;
    if (!packet_available(UINT8_MAX) || !K10_APRS_PrepareRetry(frame, length)) {
        K10_APRS_DeliveryFinished(false);
        return false;
    }
    return start_packet();
}
#endif

bool K10_TX_PacketActive(void)
{
    return tx.owner == TX_APRS;
}

bool K10_TX_Active(void)
{
    return tx.owner != TX_NONE;
}

void K10_TX_Shutdown(void)
{
    if (!K10_TX_Active())
        return;
    K10_APRS_StopPacket();
    BK4819_K10TxStop();
    K10_TXSignals_Stop();
    tx.owner = TX_NONE;
#ifdef K10PRO_CPS_APRS
    tx.usb_packet = false;
#endif
    gTxTimerCountdown_500ms = 0;
    gTxTimeoutReached = false;
}

static void finish(VfoState_t status)
{
#ifdef ENABLE_VOX
    if (tx.owner == TX_VOX)
        vox.blocked = status != VFO_STATE_NORMAL || vox.open;
#endif
    K10_TX_Shutdown();
    RADIO_SelectVfos();
    RADIO_SetupRegisters(true);
    K10_SIGNAL_KeepCall(false);
    RADIO_SetVfoState(status);
    gUpdateStatus = true;
    gUpdateDisplay = true;
}

static void end_transmission(uint32_t now)
{
    if (!K10_TXSignals_End(now)) {
        finish(VFO_STATE_NORMAL);
        return;
    }
    tx.ending_at = now;
    tx.owner = TX_END;
}

void K10_TX_Stop(void)
{
    if (K10_TX_Active())
        finish(VFO_STATE_NORMAL);
}

void K10_TX_Service(void)
{
    if (!K10_TX_Active())
        return;
    const uint32_t now = SCHEDULER_GetTick10ms();
    if (!controls_available(tx.owner == TX_APRS ? K10_APRS_TxMenu() : UINT8_MAX)) {
        finish(VFO_STATE_TX_DISABLE);
    } else if ((tx.duration && now - tx.start >= tx.duration) ||
               (tx.owner == TX_END && now - tx.ending_at >= TX_END_LIMIT_TICKS)) {
        finish(VFO_STATE_TIMEOUT);
    } else if (tx.owner == TX_PTT && !GPIO_IsPttPressed()) {
        end_transmission(now);
    } else if (tx.owner != TX_PTT && GPIO_IsPttPressed()) {
#ifdef K10PRO_APRS_REPLY
        if (tx.owner == TX_APRS && K10_APRS_TxMenu() == MENU_K10_APRS) {
            K10_APRS_CancelReply();
            ptt.ready = false;
        }
#endif
        finish(VFO_STATE_NORMAL);
    }
}

void K10_TX_Tick10ms(void)
{
    const uint32_t now = SCHEDULER_GetTick10ms();
    if (K10_TX_Active()) {
        if (!K10_TX_PacketActive() && !BK4819_K10TxReady(&tx.rf)) {
            finish(VFO_STATE_TX_DISABLE);
            return;
        }
        if ((int32_t)(now - tx.next_battery) >= 0) {
            const VfoState_t status = check_battery();
            if (status != VFO_STATE_NORMAL) {
                finish(status);
                return;
            }
            tx.next_battery = now + BATTERY_RECHECK_TICKS;
        }
        if (K10_TX_PacketActive()) {
            if (KEYBOARD_Poll() == KEY_EXIT || !K10_APRS_PollPacket(now))
                finish(VFO_STATE_NORMAL);
            return;
        }
        if (tx.owner == TX_ALARM)
            return;
        if (!K10_TXSignals_Poll(now, tx.owner == TX_PTT)) {
            finish(VFO_STATE_NORMAL);
            return;
        }
        if (tx.reply && KEYBOARD_Poll() != KEY_INVALID) {
            K10_SIGNAL_DismissRing();
            finish(VFO_STATE_NORMAL);
            return;
        }
        if (tx.owner == TX_REPLY && K10_TXSignals_Voice()) {
            tx.owner = TX_REPLY_WAIT;
            tx.ending_at = now;
        } else if (tx.owner == TX_REPLY_WAIT && now - tx.ending_at >= 20u) {
            end_transmission(now);
        }
#ifdef ENABLE_VOX
        if (tx.owner == TX_VOX) {
            const uint16_t status = BK4819_ReadRegister(BK4819_REG_0C);
            if (status == UINT16_MAX || !gEeprom.VOX_SWITCH) {
                finish(VFO_STATE_TX_DISABLE);
                return;
            }
            if (status & 1u) {
                BK4819_WriteRegister(BK4819_REG_02, 0);
                const uint16_t events = BK4819_ReadRegister(BK4819_REG_02);
                if (!events || events == UINT16_MAX) {
                    finish(VFO_STATE_TX_DISABLE);
                    return;
                }
                K10_TX_VoxEvents(events);
            }
            if (!K10_TXSignals_Voice() || (vox.open && now - vox.rise >= VOX_MIN_TICKS))
                vox.last_voice = now;
            if (!vox.open && now - vox.last_voice >= VOX_HANG_TICKS)
                end_transmission(now);
        }
#endif
        return;
    }
    char reply[15];
    if (K10_SIGNAL_TakeReply(reply) && ptt.ready && !GPIO_IsPttPressed() && gRxVfo == gTxVfo &&
        !K10_RX_CarrierPresent()
#ifdef ENABLE_VOX
        && !K10_TX_VoxListening()
#endif
    ) {
        K10_SIGNAL_KeepCall(true);
        if (start(TX_REPLY, reply) != VFO_STATE_NORMAL)
            K10_SIGNAL_KeepCall(false);
        return;
    }
#ifdef ENABLE_VOX
    if (K10_TX_VoxListening()) {
        if (!ptt.ready || GPIO_IsPttPressed() || !controls_available(UINT8_MAX) || K10_RX_CarrierPresent()) {
            vox.blocked = true;
        } else if (now - vox.rise >= VOX_MIN_TICKS) {
            const VfoState_t status = start(TX_VOX, NULL);
            if (status != VFO_STATE_NORMAL) {
                vox.blocked = true;
                RADIO_SetVfoState(status);
            }
        }
        return;
    }
#endif
    if (
#ifdef K10PRO_APRS_REPLY
        !K10_APRS_ReplyPending() &&
#endif
        ptt.ready && !GPIO_IsPttPressed() && gRxVfo == gTxVfo && !K10_RX_CarrierPresent() &&
        controls_available(UINT8_MAX) && K10_APRS_BeaconDue(now))
        send_beacon(now, true);
}
