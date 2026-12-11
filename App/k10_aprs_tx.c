/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_aprs_tx.h"

#include <string.h>

#include "audio.h"
#include "driver/bk4819.h"
#include "driver/py25q16.h"
#include "k10/aprs/ax25.h"
#include "k10/aprs/history.h"
#include "k10_gnss.h"
#include "py32f071_ll_bus.h"
#include "py32f071_ll_rcc.h"
#include "ui/menu.h"
#ifdef K10PRO_APRS_REPLY
#include "k10_aprs_reply.h"
#endif

enum { IDLE, PREPARED, RAMP, RUNNING, DONE };
static volatile uint8_t stage;
static struct aprs_modulator modulator;
static uint8_t frame[APRS_FRAME_MAX];
static uint16_t last_tone;
static uint32_t ramp_at;
static bool speaker, was_clocked, companion_valid;
static bool message, numbered, automatic_reply;
#ifdef K10PRO_APRS_REPLY
static bool retry;
#endif
static uint16_t sequence;
static char addressee[10];
static const char *message_result;
static struct aprs_position companion;
static struct {
    uint32_t loaded_at, last_attempt, last_sent;
    uint16_t period;
    uint8_t gap;
    bool loaded, sent;
} schedule;
static struct {
    uint32_t cr1, cr2, psc, arr, dier, priority;
} timer;

static bool prepare_clock(void)
{
    const unsigned prescale = LL_RCC_GetAPB1Prescaler() >> RCC_CFGR_PPRE_Pos;
    const uint32_t clock = SystemCoreClock >> (prescale > 4 ? prescale - 4u : 0u);
    const uint32_t period = (clock + 9600u) / 19200u;
    if (!period || period > UINT16_MAX || NVIC_GetEnableIRQ(TIM16_IRQn))
        return false;
    was_clocked = LL_APB1_GRP2_IsEnabledClock(LL_APB1_GRP2_PERIPH_TIM16);
    LL_APB1_GRP2_EnableClock(LL_APB1_GRP2_PERIPH_TIM16);
    if (TIM16->CR1 & TIM_CR1_CEN) {
        if (!was_clocked)
            LL_APB1_GRP2_DisableClock(LL_APB1_GRP2_PERIPH_TIM16);
        return false;
    }

    timer.cr1 = TIM16->CR1;
    timer.cr2 = TIM16->CR2;
    timer.psc = TIM16->PSC;
    timer.arr = TIM16->ARR;
    timer.dier = TIM16->DIER;
    timer.priority = NVIC_GetPriority(TIM16_IRQn);
    TIM16->CR1 = TIM16->CR2 = TIM16->DIER = 0;
    TIM16->PSC = 15;
    TIM16->ARR = period - 1u;
    TIM16->EGR = TIM_EGR_UG;
    TIM16->SR = 0;
    NVIC_SetPriority(TIM16_IRQn, 2);
    NVIC_ClearPendingIRQ(TIM16_IRQn);
    return true;
}

static void load_schedule(uint32_t now)
{
    if (schedule.loaded && now - schedule.loaded_at < 100u)
        return;
    uint16_t period;
    uint8_t gap;
    PY25Q16_ReadBuffer(0x1e022u, &period, sizeof(period));
    PY25Q16_ReadBuffer(0x1e003u, &gap, 1);
    if (period > 7200)
        period = 0;
    if (!schedule.loaded || schedule.period != period)
        schedule.last_attempt = now;
    schedule.period = period;
    schedule.gap = gap <= 60 ? gap : 0;
    schedule.loaded = true;
    schedule.loaded_at = now;
}

static bool gap_elapsed(uint32_t now)
{
    return !schedule.sent || now - schedule.last_sent >= 100u * schedule.gap;
}

bool K10_APRS_BeaconDue(uint32_t now)
{
    load_schedule(now);
    if (!schedule.period || now - schedule.last_attempt < 100u * schedule.period || !gap_elapsed(now))
        return false;
    schedule.last_attempt = now;
    return true;
}

static bool prepare_packet(unsigned size, const struct aprs_config *config)
{
    if (!size || !prepare_clock())
        return false;
    aprs_modulator_start(&modulator, frame, size, config->delay_ms);
    speaker = config->monitor;
    stage = PREPARED;
    return true;
}

bool K10_APRS_PrepareBeacon(uint32_t now, bool automatic)
{
    if (stage != IDLE)
        return false;
    load_schedule(now);
    struct aprs_config config;
    aprs_load_config(&config);
    if (!gap_elapsed(now) || (automatic && !config.auto_valid))
        return false;
    struct aprs_position position = config.fixed;
    if (config.position_source == 0 && !K10_GNSS_AprsPosition(&position))
        return false;
    if (config.position_source == 2) {
        if (!companion_valid)
            return false;
        position = companion;
    }
    return prepare_packet(aprs_position_frame(frame, &config, &position), &config);
}

bool K10_APRS_PrepareMessage(const char *recipient, const char *text, bool automatic)
{
    if (stage != IDLE)
        return false;
#ifdef K10PRO_APRS_REPLY
    retry = false;
#endif
    struct aprs_config config;
    aprs_load_config(&config);
    if (automatic)
        config.message_id = false;
    if (!prepare_packet(aprs_message_frame(frame, &config, recipient, text, sequence), &config))
        return false;
    strcpy(addressee, recipient);
    numbered = config.message_id;
    message = !automatic;
    automatic_reply = automatic;
    return true;
}

#ifdef K10PRO_CPS_APRS
bool K10_APRS_PrepareCpsPacket(const uint8_t *packet, unsigned length)
{
    struct aprs_packet decoded;
    if (stage != IDLE || length > 128u || !aprs_unpack(&decoded, packet, length))
        return false;
    struct aprs_config config;
    aprs_load_config(&config);
    memcpy(frame, packet, length);
    return prepare_packet(length, &config);
}
#endif

#ifdef K10PRO_APRS_REPLY
bool K10_APRS_PrepareRetry(const uint8_t *saved, unsigned length)
{
    if (stage != IDLE || !saved || !length || length > sizeof frame || length > UINT8_MAX)
        return false;
    struct aprs_config config;
    aprs_load_config(&config);
    memcpy(frame, saved, length);
    if (!prepare_packet(length, &config))
        return false;
    message = true;
    numbered = false;
    automatic_reply = false;
    retry = true;
    return true;
}
#endif

uint8_t K10_APRS_TxMenu(void)
{
#ifdef K10PRO_APRS_REPLY
    if (retry)
        return UINT8_MAX;
#endif
    return message ? MENU_K10_APRS_SEND : automatic_reply ? MENU_K10_APRS : UINT8_MAX;
}
const char *K10_APRS_MessageResult(void) { return message_result; }

void K10_APRS_BeginPacket(uint32_t now)
{
    if (stage != PREPARED)
        return;
    BK4819_EnterTxMute();
    BK4819_WriteRegister(BK4819_REG_31, BK4819_ReadRegister(BK4819_REG_31) & ~2u);
    BK4819_WriteRegister(BK4819_REG_21, 0x06fd);
    BK4819_WriteRegister(BK4819_REG_24, 0x8c2e);
    BK4819_WriteRegister(BK4819_REG_70, 0xc300);
    last_tone = 12389;
    BK4819_WriteRegister(BK4819_REG_71, last_tone);
    BK4819_WriteRegister(BK4819_REG_47, 0x6342);
    BK4819_K10TxModulator(true);
    ramp_at = now;
    if (message) {
#ifdef K10PRO_APRS_REPLY
        if (retry)
            message_result = "重发中";
        else
#endif
        message_result = "发送中";
        if (numbered)
            ++sequence;
    } else if (!automatic_reply) {
        schedule.sent = true;
        schedule.last_sent = now;
    }
    stage = RAMP;
}

bool K10_APRS_PollPacket(uint32_t now)
{
    if (stage == RAMP && now - ramp_at >= 5u) {
        BK4819_ExitTxMute();
        if (speaker)
            AUDIO_AudioPathOn();
        stage = RUNNING;
        TIM16->DIER = TIM_DIER_UIE;
        NVIC_EnableIRQ(TIM16_IRQn);
        TIM16->CR1 = TIM_CR1_CEN;
    }
    return stage == RAMP || stage == RUNNING;
}

void TIM16_IRQHandler(void)
{
    if (!(TIM16->SR & TIM_SR_UIF))
        return;
    TIM16->SR = ~TIM_SR_UIF;
    if (stage != RUNNING)
        return;
    const uint16_t next = aprs_modulator_step(&modulator);
    if (next != last_tone) {
        BK4819_WriteRegister(BK4819_REG_71, next);
        last_tone = next;
    }
    if (!modulator.stage) {
        BK4819_WriteRegister(BK4819_REG_71, 0);
        TIM16->CR1 = 0;
        stage = DONE;
    }
}

void K10_APRS_StopPacket(void)
{
    if (stage == IDLE)
        return;
    /* Timer IRQ is the sole BK4829 bus writer while sending packet bits. */
    NVIC_DisableIRQ(TIM16_IRQn);
    TIM16->CR1 = TIM16->DIER = 0;
    if (message) {
#ifdef K10PRO_APRS_REPLY
        if (retry) {
            if (stage == DONE)
                message_result = "已重发";
            K10_APRS_DeliveryFinished(stage == DONE);
        } else
#endif
        if (stage != PREPARED) {
            message_result = stage == DONE ? "已发送" : "已取消";
#ifdef K10PRO_APRS_HISTORY
            if (stage == DONE) {
                const unsigned depth = aprs_history_queue(APRS_OUTBOX, addressee, 2, frame, modulator.length);
                if (!depth)
                    message_result = "发出未存档";
#ifdef K10PRO_APRS_REPLY
                K10_APRS_TrackDelivery(addressee, frame, modulator.length, numbered ? depth : 0);
#endif
            }
#endif
        }
    }
#ifdef K10PRO_APRS_REPLY
    if (automatic_reply)
        K10_APRS_ReplyFinished(stage == DONE);
#endif
    automatic_reply = false;
    message = false;
#ifdef K10PRO_APRS_REPLY
    retry = false;
#endif
    stage = IDLE;
    TIM16->PSC = timer.psc;
    TIM16->ARR = timer.arr;
    TIM16->EGR = TIM_EGR_UG;
    TIM16->SR = 0;
    TIM16->CR2 = timer.cr2;
    TIM16->CR1 = timer.cr1;
    TIM16->DIER = timer.dier;
    NVIC_ClearPendingIRQ(TIM16_IRQn);
    NVIC_SetPriority(TIM16_IRQn, timer.priority);
    if (!was_clocked)
        LL_APB1_GRP2_DisableClock(LL_APB1_GRP2_PERIPH_TIM16);
}

void K10_APRS_CompanionPosition(const uint8_t body[28])
{
    struct aprs_position position = {0};
    memcpy(&position.latitude, body + 16, 4);
    memcpy(&position.longitude, body + 20, 4);
    memcpy(&position.altitude_m, body + 24, 4);
    position.ns = body[13];
    position.ew = body[14];
    if (body[12] != 1 || position.latitude > 90000000u || position.latitude / 10000u % 100u >= 60 ||
        position.longitude > 180000000u || position.longitude / 10000u % 100u >= 60 ||
        position.altitude_m > 300000 || (position.ns != 'N' && position.ns != 'S') ||
        (position.ew != 'E' && position.ew != 'W'))
        return;
    companion = position;
    companion_valid = true;
}
