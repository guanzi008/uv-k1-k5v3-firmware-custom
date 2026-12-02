/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_rx.h"

#include "driver/py25q16.h"
#include "driver/system.h"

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
};

static struct {
    bool tuned;
    bool armed;
    bool carrier;
    bool tone_match;
    bool simplex;
    DCS_CodeType_t tone_type;
    uint8_t empty_irq_ticks;
    uint8_t tone_ticks;
} rx;

static void disarm_receive(void)
{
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

bool K10_RX_SetAudioProfile(ModulationMode_t mode, bool narrow)
{
    const uint16_t state = BK4819_ReadRegister(BK4819_REG_31);
    if (state == UINT16_MAX)
        return false;

    /* CHI 8.01.49 at 0x08006740 selects bandwidth before clearing the decoder. */
    const bool usb = mode == MODULATION_USB;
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

static unsigned calibration_band(uint32_t units)
{
    static const uint32_t bands[][2] = {
        {2500000, 7600000}, {10800000, 13599990}, {13600000, 17399990},
        {17400000, 34999990}, {35000000, 39999990}, {40000000, 46999990},
        {47000000, 58000000},
    };
    for (unsigned band = 0; band < sizeof(bands) / sizeof(bands[0]); ++band)
        if (units >= bands[band][0] && units <= bands[band][1])
            return band;
    return BAND6_400MHz;
}

static bool apply_squelch(VFO_Info_t *vfo)
{
    const uint8_t level = vfo->SquelchLevel <= 9 ? vfo->SquelchLevel : 4;
    uint8_t limits[6] = {0, 0, 127, 127, 255, 255};
    if (level != 0) {
        uint8_t pairs[12];
        /* 0x0800572C selects a row by the effective receive frequency. */
        const unsigned band = calibration_band(vfo->pRX->Frequency);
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
    const FREQ_Config_t *channel = vfo->pRX;
    const uint16_t base_mask = CARRIER_OPEN | CARRIER_CLOSE | CTCSS_MATCH | CTCSS_LOST;
    if (vfo->Modulation == MODULATION_FM) {
        if (channel->CodeType == CODE_TYPE_CONTINUOUS_TONE &&
            channel->Code < sizeof(CTCSS_Options) / sizeof(CTCSS_Options[0])) {
            rx.tone_type = CODE_TYPE_CONTINUOUS_TONE;
            BK4819_WriteRegister(BK4819_REG_51, 0x9040);
            BK4819_WriteRegister(BK4819_REG_07, CTCSS_Options[channel->Code] * 2065u / 1000u);
            BK4819_WriteRegister(BK4819_REG_07, 0x21ce);
            return base_mask | CTCSS_TAIL;
        }
        if ((channel->CodeType == CODE_TYPE_DIGITAL || channel->CodeType == CODE_TYPE_REVERSE_DIGITAL) &&
            channel->Code < DCS_OPTION_COUNT) {
            rx.tone_type = channel->CodeType;
            const uint32_t code = DCS_GetGolayCodeWord(channel->CodeType, channel->Code);
            BK4819_WriteRegister(BK4819_REG_51, 0x8020);
            BK4819_WriteRegister(BK4819_REG_07, 0x0ad7);
            BK4819_WriteRegister(BK4819_REG_08, code & 0xfffu);
            BK4819_WriteRegister(BK4819_REG_08, 0x8000u | (code >> 12));
            return base_mask | DCS_MATCH | DCS_LOST;
        }
    }
    BK4819_WriteRegister(BK4819_REG_51, 0x9040);
    BK4819_WriteRegister(BK4819_REG_07, 550u * 2065u / 1000u);
    BK4819_WriteRegister(BK4819_REG_52, 0x008f);
    return base_mask;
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

void K10_RX_Configure(VFO_Info_t *vfo)
{
    disarm_receive();
    BK4819_WriteRegister(BK4819_REG_30, 0);
    const uint32_t frequency = vfo->pRX->Frequency;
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
    rx.simplex = frequency == vfo->pTX->Frequency;
    if (!drain_interrupts() || !apply_squelch(vfo))
        return;

    const uint16_t mask = apply_tone(vfo);
    BK4819_WriteRegister(BK4819_REG_3F, mask);
    BK4819_RX_TurnOn();
    rx.armed = true;
}

static void receive_events(uint16_t status, uint16_t events)
{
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
        rx.carrier = false;
        rx.tone_match = false;
        rx.tone_ticks = 0;
    } else if (rx.tone_match) {
        rx.tone_ticks = 0;
    } else if (matched && rx.carrier && rx.simplex) {
        rx.tone_ticks = SIMPLEX_TONE_HOLD_TICKS;
    }
    BK4819_ToggleGpioOut(BK4819_GPIO6_PIN2_GREEN, rx.carrier);
}

static bool audio_qualified(void)
{
    return rx.carrier && (rx.tone_type == CODE_TYPE_OFF || rx.tone_match || rx.tone_ticks != 0);
}

bool K10_RX_Poll10ms(void)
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
    const bool retry = rx.empty_irq_ticks != 0;
    if (retry && --rx.empty_irq_ticks)
        return audio_qualified();

    const uint16_t status = BK4819_ReadRegister(BK4819_REG_0C);
    if (status == UINT16_MAX) {
        K10_RX_Stop();
        return false;
    }
    if (!retry) {
        if (!(status & IRQ_PENDING))
            return audio_qualified();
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
        receive_events(status, events);
    return audio_qualified();
}
