/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_gnss.h"

#include <string.h>

#include "driver/bk4819.h"
#if defined(K10PRO_FT8) || defined(K10PRO_DOPPLER)
#include "scheduler.h"
#endif
#ifdef K10PRO_TX
#include "k10/aprs/ax25.h"
#endif
#include "py32f071_ll_bus.h"
#include "py32f071_ll_gpio.h"
#include "py32f071_ll_rcc.h"

enum { RX_PIN = LL_GPIO_PIN_10, TX_PIN = LL_GPIO_PIN_9 };
static const uint32_t baud_rates[] = {9600, 38400, 115200};
static const char output_config[] = "$PCAS03,1,1,1,0,1,1,1,1*03\r\n";
static volatile uint8_t buffer[256], head, tail;
static volatile bool lost_input;
static struct gnss_receiver receiver;
static uint32_t now_ms, baud_since;
static uint32_t saved_brr, saved_cr1, saved_cr2, saved_cr3;
static uint8_t baud_index, command_byte;
static bool active, locked, command_active, clock_was_on, shown_valid;

struct pin_state {
    uint8_t mode, type, speed, pull, alternate;
};
static struct pin_state saved_rx, saved_tx;

static struct pin_state capture_pin(uint32_t pin)
{
    return (struct pin_state){
        LL_GPIO_GetPinMode(GPIOA, pin), LL_GPIO_GetPinOutputType(GPIOA, pin),
        LL_GPIO_GetPinSpeed(GPIOA, pin), LL_GPIO_GetPinPull(GPIOA, pin),
        LL_GPIO_GetAFPin_8_15(GPIOA, pin),
    };
}

static void configure_pin(uint32_t pin)
{
    LL_GPIO_SetPinOutputType(GPIOA, pin, LL_GPIO_OUTPUT_PUSHPULL);
    LL_GPIO_SetPinSpeed(GPIOA, pin, LL_GPIO_SPEED_FREQ_VERY_HIGH);
    LL_GPIO_SetPinPull(GPIOA, pin, LL_GPIO_PULL_UP);
    LL_GPIO_SetAFPin_8_15(GPIOA, pin, LL_GPIO_AF1_USART1);
    LL_GPIO_SetPinMode(GPIOA, pin, LL_GPIO_MODE_ALTERNATE);
}

static void restore_pin(uint32_t pin, struct pin_state saved)
{
    LL_GPIO_SetPinMode(GPIOA, pin, LL_GPIO_MODE_INPUT);
    LL_GPIO_SetAFPin_8_15(GPIOA, pin, saved.alternate);
    LL_GPIO_SetPinOutputType(GPIOA, pin, saved.type);
    LL_GPIO_SetPinSpeed(GPIOA, pin, saved.speed);
    LL_GPIO_SetPinPull(GPIOA, pin, saved.pull);
    LL_GPIO_SetPinMode(GPIOA, pin, saved.mode);
}

static uint32_t peripheral_clock(void)
{
    const uint32_t prescaler = LL_RCC_GetAPB1Prescaler() >> RCC_CFGR_PPRE_Pos;
    return SystemCoreClock >> (prescaler >= 4 ? prescaler - 3u : 0u);
}

static void receive_at_baud(void)
{
    const uint32_t baud = baud_rates[baud_index];
    NVIC_DisableIRQ(USART1_IRQn);
    USART1->CR1 = 0;
    USART1->BRR = (peripheral_clock() + baud / 2u) / baud;
    (void)USART1->SR;
    (void)USART1->DR;
    head = tail = 0;
    lost_input = false;
    receiver.length = 0;
    NVIC_ClearPendingIRQ(USART1_IRQn);
    USART1->CR1 = USART_CR1_UE | USART_CR1_RE | USART_CR1_RXNEIE;
    NVIC_EnableIRQ(USART1_IRQn);
}

bool K10_GNSS_Start(void)
{
    if (active)
        return true;
    if (!BK4819_K10IsPresent() || peripheral_clock() < 115200u * 16u)
        return false;

    const uint32_t clock = LL_APB1_GRP2_PERIPH_USART1;
    clock_was_on = LL_APB1_GRP2_IsEnabledClock(clock);
    LL_APB1_GRP2_EnableClock(clock);
    if (USART1->CR1 & USART_CR1_UE) {
        if (!clock_was_on)
            LL_APB1_GRP2_DisableClock(clock);
        return false;  /* An enabled USART1 belongs to its current client. */
    }

    saved_cr1 = USART1->CR1;
    saved_cr2 = USART1->CR2;
    saved_cr3 = USART1->CR3;
    saved_brr = USART1->BRR;
    saved_rx = capture_pin(RX_PIN);
    configure_pin(RX_PIN);
    USART1->CR2 = 0;
    USART1->CR3 = 0;
    memset(&receiver, 0, sizeof(receiver));
    locked = command_active = shown_valid = false;
    command_byte = baud_index = 0;
    baud_since = now_ms;
    receive_at_baud();
    BK4819_K10GnssPower(true);
    active = true;
    return true;
}

static void finish_command(void)
{
    if (command_active) {
        USART1->CR1 &= ~USART_CR1_TE;
        restore_pin(TX_PIN, saved_tx);
        command_active = false;
    }
}

void K10_GNSS_Stop(void)
{
    if (!active)
        return;

    finish_command();
    NVIC_DisableIRQ(USART1_IRQn);
    USART1->CR1 = 0;
    USART1->CR2 = saved_cr2;
    USART1->CR3 = saved_cr3;
    USART1->BRR = saved_brr;
    USART1->CR1 = saved_cr1;
    NVIC_ClearPendingIRQ(USART1_IRQn);
    restore_pin(RX_PIN, saved_rx);
    if (!clock_was_on)
        LL_APB1_GRP2_DisableClock(LL_APB1_GRP2_PERIPH_USART1);
    BK4819_K10GnssPower(false);
    active = false;
}

bool K10_GNSS_Enabled(void)
{
    return active;
}

void K10_GNSS_Tick10ms(void)
{
    now_ms += 10u;
}

void USART1_IRQHandler(void)
{
    const uint32_t status = USART1->SR;
    if (status & (USART_SR_RXNE | 0x0fu)) {
        const uint8_t byte = USART1->DR;
        const uint8_t next = head + 1u;
        if ((status & 0x0fu) || next == tail) {
            lost_input = true;
        } else if (!lost_input) {
            buffer[head] = byte;
            head = next;
        }
    }
}

static void send_config(void)
{
    if (!command_active) {
        if (command_byte == sizeof(output_config) - 1u)
            return;
        saved_tx = capture_pin(TX_PIN);
        configure_pin(TX_PIN);
        USART1->CR1 |= USART_CR1_TE;
        command_active = true;
    }
    if (USART1->SR & USART_SR_TC) {
        if (command_byte < sizeof(output_config) - 1u)
            USART1->DR = (uint8_t)output_config[command_byte++];
        else
            finish_command();
    }
}

bool K10_GNSS_Poll(void)
{
    if (!active)
        return false;

#if defined(K10PRO_FT8) || defined(K10PRO_DOPPLER)
    now_ms = SCHEDULER_GetTick10ms() * 10u;
#endif
    if (lost_input) {
        NVIC_DisableIRQ(USART1_IRQn);
        tail = head;
        lost_input = false;
        NVIC_EnableIRQ(USART1_IRQn);
        receiver.length = 0;
    }
    bool updated = false;
    for (unsigned bytes = 0; bytes < sizeof(buffer) && tail != head; ++bytes) {
        const char byte = buffer[tail++];
        updated |= gnss_feed(&receiver, byte, now_ms);
    }
    locked |= updated;
    if (receiver.gsv_seen)
        send_config();
    if (!locked && now_ms - baud_since >= 3000u) {
        baud_index = (baud_index + 1u) % (sizeof(baud_rates) / sizeof(baud_rates[0]));
        baud_since = now_ms;
        receive_at_baud();
    }
    const bool valid = receiver.valid && now_ms - receiver.fix_ms <= GNSS_FIX_MAX_AGE_MS;
    const bool changed = valid != shown_valid;
    shown_valid = valid;
    return updated || changed;
}

bool K10_GNSS_Fix(struct gnss_fix *fix)
{
    return active && gnss_snapshot(&receiver, now_ms, fix);
}

uint32_t K10_GNSS_FixAge(void)
{
    return now_ms - receiver.fix_ms;
}

unsigned K10_GNSS_Dimension(void)
{
    return receiver.dimension;
}

#ifdef K10PRO_TX
bool K10_GNSS_AprsPosition(struct aprs_position *position)
{
    if (!active || !receiver.gga_valid || !receiver.gga_ns || receiver.dimension < 2 ||
        now_ms - receiver.gga_ms > GNSS_FIX_MAX_AGE_MS)
        return false;
    const bool motion = receiver.valid && now_ms - receiver.fix_ms <= GNSS_FIX_MAX_AGE_MS;
    *position = (struct aprs_position){
        .latitude = receiver.gga_latitude, .longitude = receiver.gga_longitude,
        .altitude_m = receiver.gga_msl_m > 0 ? (uint32_t)receiver.gga_msl_m : 0,
        .ns = receiver.gga_ns, .ew = receiver.gga_ew,
        .speed = motion && receiver.fix.has_speed ? receiver.fix.speed_knots : 0,
        .course = motion && receiver.fix.has_course ? receiver.fix.course_deg : 0,
    };
    return true;
}
#endif
