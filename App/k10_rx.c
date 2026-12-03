/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_rx.h"

#include "app/chFrScanner.h"
#include "audio.h"
#include "driver/py25q16.h"
#include "driver/system.h"
#include "k10_aprs.h"
#include "k10_channels.h"
#include "k10_signaling.h"
#if defined(K10PRO_TX) && defined(ENABLE_VOX)
#include "k10_tx.h"
#endif

enum {
    IRQ_PENDING = 1u << 0,
    CARRIER_ACTIVE = 1u << 1,
    CARRIER_OPEN = 1u << 2,
    CARRIER_CLOSE = 1u << 3,
    CTCSS_MATCH = 1u << 6,
    CTCSS_LOST = 1u << 7,
    DCS_MATCH = 1u << 8,
    DCS_LOST = 1u << 9,
    CTCSS_TAIL = 1u << 10,
    EMPTY_IRQ_RETRY_TICKS = 18,
    SIMPLEX_TONE_HOLD_TICKS = 100,
    TAIL_MUTE_TICKS = 40,
};

static struct {
    bool tuned;
    bool armed;
    bool carrier;
    bool tone_match;
    bool simplex;
    bool tail_armed;
    uint8_t tone_type;
    uint8_t empty_irq_ticks;
    uint8_t tone_ticks;
    uint8_t tail_ticks;
} rx;

enum { BEEP_IDLE, BEEP_PENDING, BEEP_RAMP, BEEP_SOUND, BEEP_GAP };
static struct {
    uint16_t af, gain, tone, pitch, requested;
    uint8_t phase, wait, ticks, count;
    bool ring;
} beep;

static void cancel_beep(void)
{
    if (beep.phase >= BEEP_RAMP) {
        AUDIO_AudioPathOff();
        BK4819_WriteRegister(BK4819_REG_70, beep.tone);
        BK4819_WriteRegister(BK4819_REG_50, beep.gain);
        BK4819_WriteRegister(BK4819_REG_71, beep.pitch);
        BK4819_WriteRegister(BK4819_REG_47, beep.af);
        BK4819_RX_TurnOn();
    }
    beep.phase = BEEP_IDLE;
}

static void request_beep(unsigned pitch, unsigned duration, unsigned repetitions, bool ring)
{
    if (!rx.armed || rx.carrier || rx.empty_irq_ticks || beep.phase != BEEP_IDLE ||
        !repetitions || !duration || GPIO_IsPttPressed())
        return;
    if (BK4819_ReadRegister(BK4819_REG_30) != 0xbff1)
        return;
    beep.requested = ring ? 4542 : (pitch * 10324u + 500u) / 1000u;
    beep.wait = 2;
    beep.ticks = (duration + 9u) / 10u;
    beep.count = repetitions;
    beep.ring = ring;
    beep.phase = BEEP_PENDING;
}

void K10_RX_RequestBeep(unsigned pitch, unsigned duration, unsigned repetitions)
{
    request_beep(pitch, duration, repetitions, false);
}

void K10_RX_RequestRing(void)
{
    request_beep(440, 500, 1, true);
}

void K10_RX_DismissRing(void)
{
    if (beep.ring)
        cancel_beep();
}

static void beep_tick(void)
{
    if (beep.phase == BEEP_IDLE)
        return;
    if (GPIO_IsPttPressed()) {
        cancel_beep();
        return;
    }
    if (--beep.wait)
        return;
    switch (beep.phase) {
    case BEEP_PENDING:
        beep.af = BK4819_ReadRegister(BK4819_REG_47);
        beep.gain = BK4819_ReadRegister(BK4819_REG_50);
        beep.tone = BK4819_ReadRegister(BK4819_REG_70);
        beep.pitch = BK4819_ReadRegister(BK4819_REG_71);
        beep.phase = BEEP_RAMP;  /* Restore the saved registers on any setup failure. */
        BK4819_WriteRegister(BK4819_REG_50, 0xbb18);
        BK4819_WriteRegister(BK4819_REG_47, 0x6342);
        BK4819_WriteRegister(BK4819_REG_70, 0xa300);
        BK4819_WriteRegister(BK4819_REG_30, 0);
        if (!BK4819_K10StartLocalTone()) {
            cancel_beep();
            break;
        }
        BK4819_WriteRegister(BK4819_REG_71, beep.requested);
        SYSTEM_DelayMs(2);
        AUDIO_AudioPathOn();
        beep.wait = 6;
        break;
    case BEEP_GAP:
        if (!beep.count) {
            AUDIO_AudioPathOff();
            SYSTEM_DelayMs(5);
            cancel_beep();
            break;
        }
        [[fallthrough]];
    case BEEP_RAMP:
        BK4819_WriteRegister(BK4819_REG_50, 0x3b18);
        beep.phase = BEEP_SOUND;
        beep.wait = beep.ticks;
        break;
    case BEEP_SOUND:
        BK4819_WriteRegister(BK4819_REG_50, 0xbb18);
        beep.phase = BEEP_GAP;
        beep.wait = 2;
        --beep.count;
        break;
    }
}

static void disarm_receive(void)
{
    cancel_beep();
    K10_APRS_StopCapture();
    K10_SIGNAL_Stop();
    BK4819_WriteRegister(BK4819_REG_3F, 0);
    BK4819_ToggleGpioOut(BK4819_GPIO6_PIN2_GREEN, false);
    rx = (typeof(rx)){0};
}

void K10_RX_Stop(void)
{
    disarm_receive();
    BK4819_Sleep();
    BK4819_ToggleGpioOut(BK4819_GPIO0_PIN28_RX_ENABLE, false);
}

bool K10_RX_IsTuned(void)
{
    return rx.tuned;
}

#ifdef K10PRO_TX
bool K10_RX_Ready(void)
{
    return rx.armed && !rx.empty_irq_ticks;
}
#endif

bool K10_RX_CarrierPresent(void)
{
    return rx.carrier;
}

void K10_RX_RestoreAudio(void)
{
    const ModulationMode_t mode = gRxVfo->Modulation;
    BK4819_SetAF(mode == MODULATION_USB || mode == MODULATION_CW ?
                 BK4819_AF_BASEBAND2 : BK4819_AF_FM);
}

bool K10_RX_SetAudioProfile(ModulationMode_t mode, bool narrow)
{
    const uint16_t state = BK4819_ReadRegister(BK4819_REG_31);
    if (state == UINT16_MAX)
        return false;

    /* CHI 8.01.49 at 0x08006740 selects bandwidth before clearing the decoder. */
    const bool usb = mode == MODULATION_USB || mode == MODULATION_CW;
    const bool am = mode == MODULATION_AM;
    BK4819_WriteRegister(BK4819_REG_43, am ? 0x345c : usb ? 0x005c : narrow ? 0x4048 : 0x3028);
    BK4819_WriteRegister(BK4819_REG_31, state & 0xfff0u);
    BK4819_WriteRegister(BK4819_REG_51, 0);
    BK4819_WriteRegister(BK4819_REG_24, 0);
    BK4819_WriteRegister(0x42, 0x6b5a);
    BK4819_WriteRegister(0x2a, 0x7400);
    BK4819_WriteRegister(BK4819_REG_2B, 0);
    BK4819_WriteRegister(0x2f, 0x9890);
    BK4819_WriteRegister(BK4819_REG_52, 0x028f);

    if (am || usb) {
        BK4819_WriteRegister(BK4819_REG_31, (state & 0xfff0u) | 1u);
        BK4819_WriteRegister(0x42, 0x6f5c);
        BK4819_WriteRegister(0x2a, 0x7434);
        BK4819_WriteRegister(BK4819_REG_2B, 0x0400);
        BK4819_WriteRegister(0x2f, 0x9990);
    }
    BK4819_WriteRegister(BK4819_REG_3D, usb ? 0 : 0x2aab);
    BK4819_WriteRegister(BK4819_REG_47, usb ? 0x6542 : 0x6142);
    return true;
}

static bool apply_squelch(VFO_Info_t *vfo)
{
    const uint8_t level = vfo->SquelchLevel <= 9 ? vfo->SquelchLevel : 4;
    uint8_t limits[6] = {0, 0, 127, 127, 255, 255};
    if (level != 0) {
        uint8_t pairs[12];
        /* 0x0800572C selects a row by the effective receive frequency. */
        unsigned band = K10_CHANNEL_StockBand(vfo->pRX->Frequency);
        if (band >= BAND_N_ELEM)
            band = BAND6_400MHz;
        PY25Q16_ReadBuffer(0x20000u + 24u * band, pairs, sizeof(pairs));
        bool erased = true;
        for (unsigned i = 0; i < sizeof(limits); ++i) {
            const uint8_t base = pairs[2 * i], step = pairs[2 * i + 1];
            const uint8_t value = base + (level - 1u) * step;
            const bool noise = i == 2 || i == 3;
            limits[i] = noise && value > 127 ? 127 : value;
            erased &= base == UINT8_MAX && step == UINT8_MAX;
        }
        if (erased)
            return false;
    }

    vfo->SquelchOpenRSSIThresh = limits[0];
    vfo->SquelchCloseRSSIThresh = limits[1];
    vfo->SquelchOpenNoiseThresh = limits[2];
    vfo->SquelchCloseNoiseThresh = limits[3];
    vfo->SquelchOpenGlitchThresh = limits[4];
    vfo->SquelchCloseGlitchThresh = limits[5];

    BK4819_WriteRegister(BK4819_REG_70, 0);
    BK4819_WriteRegister(BK4819_REG_4D, 0xa000u | limits[4]);
    BK4819_WriteRegister(BK4819_REG_4E, 0x6f00u | limits[5]);
    BK4819_WriteRegister(BK4819_REG_4F, ((uint16_t)limits[3] << 8) | limits[2]);
    BK4819_WriteRegister(BK4819_REG_78, ((uint16_t)limits[0] << 8) | limits[1]);
    return true;
}

static uint16_t apply_tone(const VFO_Info_t *vfo)
{
    const uint32_t tone = vfo->Modulation == MODULATION_FM ? K10_CHANNEL_Tone(vfo->pRX) : 0;
    rx.tone_type = tone >> 24;
    uint32_t value = tone & 0xffffffu;
    const uint16_t base_mask = CARRIER_OPEN | CARRIER_CLOSE | CTCSS_MATCH | CTCSS_LOST;
    if (rx.tone_type <= CODE_TYPE_CONTINUOUS_TONE) {
        BK4819_WriteRegister(BK4819_REG_51, 0x9040);
        const unsigned tenths_hz = rx.tone_type == CODE_TYPE_OFF ? 550u : value;
        BK4819_WriteRegister(BK4819_REG_07, tenths_hz * 2065u / 1000u);
        if (rx.tone_type == CODE_TYPE_OFF) {
            BK4819_WriteRegister(BK4819_REG_52, 0x008f);
            return base_mask;
        }
        BK4819_WriteRegister(BK4819_REG_07, 0x21ce);
        return base_mask | CTCSS_TAIL;
    }

    if (rx.tone_type < K10_TONE_RAW23)
        value = DCS_GetGolayCodeWordForValue(rx.tone_type, value);
    BK4819_WriteRegister(BK4819_REG_51, rx.tone_type == K10_TONE_RAW24 ? 0x8820 : 0x8020);
    BK4819_WriteRegister(BK4819_REG_07, 0x0ad7);
    BK4819_WriteRegister(BK4819_REG_08, value & 0xfffu);
    BK4819_WriteRegister(BK4819_REG_08, 0x8000u | (value >> 12));
    return base_mask | DCS_MATCH | DCS_LOST;
}

static bool drain_interrupts(void)
{
    for (unsigned attempt = 0; attempt <= 8; ++attempt) {
        const uint16_t status = BK4819_ReadRegister(BK4819_REG_0C);
        if (status == UINT16_MAX) {
            K10_RX_Stop();
            return false;
        }
        if (!(status & IRQ_PENDING))
            return true;
        if (attempt != 8) {
            BK4819_WriteRegister(BK4819_REG_02, 0);
            SYSTEM_DelayMs(1);
        }
    }
    return false;
}

unsigned K10_RX_CwPitch(void)
{
    uint8_t offset[2];
    PY25Q16_ReadBuffer(0x13032u, offset, sizeof(offset));
    const unsigned pitch = offset[0] | (unsigned)offset[1] << 8;
    return pitch >= 400 && pitch <= 1500 ? pitch : 800;
}

void K10_RX_ConfigureFrequency(VFO_Info_t *vfo, uint32_t nominal)
{
    disarm_receive();
    BK4819_WriteRegister(BK4819_REG_30, 0);
    uint32_t frequency = nominal;
    if (vfo->Modulation == MODULATION_CW)
        frequency += K10_RX_CwPitch() / 10u;
    if (!BK4819_K10IsPresent() || RX_freq_check(frequency) ||
        !K10_RX_SetAudioProfile(vfo->Modulation, vfo->CHANNEL_BANDWIDTH == BANDWIDTH_NARROW)) {
        K10_RX_Stop();
        return;
    }

    BK4819_PickRXFilterPathBasedOnFrequency(frequency);
    BK4819_SetFrequency(frequency);
    BK4819_ToggleGpioOut(BK4819_GPIO0_PIN28_RX_ENABLE, true);
    BK4819_SetRxAudioGain();
    BK4819_RX_TurnOn();
    const uint32_t lo = BK4819_ReadRegister(BK4819_REG_38);
    const uint32_t hi = BK4819_ReadRegister(BK4819_REG_39);
    if (((hi << 16) | lo) != frequency) {
        K10_RX_Stop();
        return;
    }

    rx.tuned = true;
    rx.simplex = nominal == vfo->pTX->Frequency;
    if (!drain_interrupts() || !apply_squelch(vfo))
        return;

    const bool weather = IS_NOAA_CHANNEL(vfo->CHANNEL_SAVE);
    uint16_t mask = CARRIER_OPEN | CARRIER_CLOSE;
    if (!weather)
        mask = apply_tone(vfo) | K10_SIGNAL_Configure(vfo);
#if defined(K10PRO_TX) && defined(ENABLE_VOX)
    mask |= K10_TX_ArmVox(weather ? MODULATION_AM : vfo->Modulation);
#endif
    rx.tail_armed = !weather && vfo->Modulation == MODULATION_FM && (rx.tone_type || vfo->SquelchLevel);
    BK4819_WriteRegister(BK4819_REG_3F, mask);
    BK4819_RX_TurnOn();
    rx.armed = true;
}

void K10_RX_Configure(VFO_Info_t *vfo)
{
    K10_RX_ConfigureFrequency(vfo, vfo->pRX->Frequency);
}

static void close_carrier(void)
{
    rx.carrier = false;
    rx.tone_match = false;
    rx.tone_ticks = 0;
    rx.tail_ticks = 0;
}

static void receive_events(uint16_t status, uint16_t events, bool listening)
{
    if (events & BK4819_REG_02_DTMF_5TONE_FOUND)
        K10_SIGNAL_Decode();
#if defined(K10PRO_TX) && defined(ENABLE_VOX)
    K10_TX_VoxEvents(events);
#endif
    const bool matched = rx.tone_match;
    if (rx.tone_type == CODE_TYPE_CONTINUOUS_TONE) {
        if (events & CTCSS_MATCH)
            rx.tone_match = true;
        if (events & CTCSS_LOST)
            rx.tone_match = false;
    } else if (rx.tone_type != CODE_TYPE_OFF) {
        if (events & DCS_MATCH)
            rx.tone_match = BK4819_GetCDCSSCodeType() == CDCSS_POSITIVE_CODE;
        if (events & DCS_LOST)
            rx.tone_match = false;
    }

    if (events & CARRIER_OPEN)
        rx.carrier = true;
    if ((events & CARRIER_CLOSE) && !(status & CARRIER_ACTIVE)) {
#ifdef K10PRO_TX
        if (rx.carrier)
            K10_SIGNAL_CarrierClosed();
#endif
        close_carrier();
    } else if (rx.tone_match) {
        rx.tone_ticks = 0;
    } else if (matched && rx.carrier && rx.simplex) {
        rx.tone_ticks = SIMPLEX_TONE_HOLD_TICKS;
    }
    const uint16_t tail = rx.tone_type == CODE_TYPE_CONTINUOUS_TONE ? CTCSS_TAIL : CTCSS_MATCH;
    if (listening && rx.tail_armed && rx.carrier && !rx.tail_ticks && (events & tail))
        rx.tail_ticks = TAIL_MUTE_TICKS;
    BK4819_ToggleGpioOut(BK4819_GPIO6_PIN2_GREEN, rx.carrier);
}

static bool audio_qualified(void)
{
    const bool qualified = rx.carrier && (rx.tone_type == CODE_TYPE_OFF || rx.tone_match || rx.tone_ticks || rx.tail_ticks);
    return K10_SIGNAL_QualifyAudio(qualified, gScanStateDir != SCAN_OFF || gCssBackgroundScan);
}

bool K10_RX_TailMuted(void)
{
    return rx.tail_ticks != 0;
}

bool K10_RX_Poll10ms(bool listening)
{
    if (!rx.tuned)
        return false;
    if (!rx.armed) {
        if (BK4819_ReadRegister(BK4819_REG_0C) == UINT16_MAX)
            K10_RX_Stop();
        return false;
    }

    if (rx.tone_ticks)
        --rx.tone_ticks;
    if (rx.tail_ticks && --rx.tail_ticks == 0) {
        close_carrier();
        BK4819_ToggleGpioOut(BK4819_GPIO6_PIN2_GREEN, false);
        return audio_qualified();
    }
    const bool retry = rx.empty_irq_ticks != 0;
    if (retry && --rx.empty_irq_ticks)
        return audio_qualified();

    const uint16_t status = BK4819_ReadRegister(BK4819_REG_0C);
    if (status == UINT16_MAX) {
        K10_RX_Stop();
        return false;
    }
    if (!retry) {
        if (!(status & IRQ_PENDING)) {
            beep_tick();
            return audio_qualified();
        }
        cancel_beep();
        BK4819_WriteRegister(BK4819_REG_02, 0);
    }
    const uint16_t events = BK4819_ReadRegister(BK4819_REG_02);
    if (events == UINT16_MAX) {
        K10_RX_Stop();
        return false;
    }
    if (!retry && events == 0)
        rx.empty_irq_ticks = EMPTY_IRQ_RETRY_TICKS;
    else
        receive_events(status, events, listening);
    return audio_qualified();
}
