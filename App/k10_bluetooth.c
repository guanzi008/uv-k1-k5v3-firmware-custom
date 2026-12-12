/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_bluetooth.h"

#include <string.h>

#include "driver/bk4819.h"
#include "py32f071_ll_bus.h"
#include "py32f071_ll_dma.h"
#include "py32f071_ll_gpio.h"
#include "py32f071_ll_rcc.h"
#include "py32f071_ll_system.h"

enum { RING = 200 };
static struct k10_cps_stream cps;
static volatile uint8_t incoming[RING];
static uint16_t tail, sent;
#ifdef K10PRO_APRS_NOTIFICATIONS
static uint8_t aprs_packet[K10_CPS_APRS_REPORT_BYTES], aprs_length;

void K10_Bluetooth_ReportAprs(const uint8_t *packet, unsigned length)
{
    if (cps.bluetooth != K10_BT_LINKED)
        return;
    aprs_length = length > sizeof(aprs_packet) ? sizeof(aprs_packet) : length;
    memcpy(aprs_packet, packet, aprs_length);
}
#endif
static bool clock_was_on;
static uint32_t brr, cr1, cr2, cr3, ccr, cpar, cmar, cndtr, remap;
static uint32_t pins_before[5];
static const uint8_t pin_registers[] = {0, 4, 8, 12, 0x24};
static const uint32_t pin_masks[] = {15u << 20, 3u << 10, 15u << 20, 15u << 20, 255u << 8};

static volatile uint32_t *pin_register(unsigned i)
{
    return (volatile uint32_t *)(GPIOB_BASE + pin_registers[i]);
}

static void start_dma(void)
{
    DMA1_Channel6->CCR = 0;
    DMA1->IFCR = DMA_IFCR_CGIF6;
    DMA1_Channel6->CPAR = (uint32_t)(uintptr_t)&USART3->DR;
    DMA1_Channel6->CMAR = (uint32_t)(uintptr_t)incoming;
    DMA1_Channel6->CNDTR = RING;
    DMA1_Channel6->CCR = DMA_CCR_EN | DMA_CCR_CIRC | DMA_CCR_MINC;
    tail = sent = 0;
#ifdef K10PRO_APRS_NOTIFICATIONS
    aprs_length = 0;
#endif
}

bool K10_Bluetooth_Start(void)
{
    if (cps.bluetooth)
        return true;
    if (!BK4819_K10IsPresent() ||
        (LL_AHB1_GRP1_IsEnabledClock(LL_AHB1_GRP1_PERIPH_DMA1) && (DMA1_Channel6->CCR & DMA_CCR_EN)))
        return false;
    const uint32_t prescale = LL_RCC_GetAPB1Prescaler() >> RCC_CFGR_PPRE_Pos;
    const uint32_t clock = SystemCoreClock >> (prescale >= 4 ? prescale - 3u : 0u);
    if (clock < 115200u * 16u)
        return false;
    clock_was_on = LL_APB1_GRP1_IsEnabledClock(LL_APB1_GRP1_PERIPH_USART3);
    LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_USART3);
    if (USART3->CR1 & USART_CR1_UE) {
        if (!clock_was_on)
            LL_APB1_GRP1_DisableClock(LL_APB1_GRP1_PERIPH_USART3);
        return false;
    }
    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_DMA1);
    LL_APB1_GRP2_EnableClock(LL_APB1_GRP2_PERIPH_SYSCFG);
    for (unsigned i = 0; i < sizeof(pin_registers); ++i)
        pins_before[i] = *pin_register(i) & pin_masks[i];
    LL_GPIO_InitTypeDef gpio;
    LL_GPIO_StructInit(&gpio);
    gpio.Pin = LL_GPIO_PIN_10 | LL_GPIO_PIN_11;
    gpio.Mode = LL_GPIO_MODE_ALTERNATE;
    gpio.Speed = LL_GPIO_SPEED_FREQ_VERY_HIGH;
    gpio.Pull = LL_GPIO_PULL_UP;
    gpio.Alternate = LL_GPIO_AF4_USART3;
    LL_GPIO_Init(GPIOB, &gpio);
    brr = USART3->BRR;
    cr1 = USART3->CR1;
    cr2 = USART3->CR2;
    cr3 = USART3->CR3;
    ccr = DMA1_Channel6->CCR;
    cpar = DMA1_Channel6->CPAR;
    cmar = DMA1_Channel6->CMAR;
    cndtr = DMA1_Channel6->CNDTR;
    remap = SYSCFG->CFGR4 & SYSCFG_CFGR4_DMA6_MAP;
    LL_SYSCFG_SetDMARemap(DMA1, LL_DMA_CHANNEL_6, LL_SYSCFG_DMA_MAP_USART3_RD);
    USART3->CR1 = 0;
    USART3->BRR = (clock + 57600u) / 115200u;
    USART3->CR2 = 0;
    USART3->CR3 = USART_CR3_DMAR;
    (void)USART3->SR;
    (void)USART3->DR;
    K10_CPS_Reset(&cps, K10_BT_WAIT);
    start_dma();
    USART3->CR1 = USART_CR1_UE | USART_CR1_TE | USART_CR1_RE;
    BK4819_K10BluetoothPower(true);
    return true;
}

void K10_Bluetooth_Stop(void)
{
    if (!cps.bluetooth)
        return;
    USART3->CR1 = 0;
    USART3->CR3 = 0;
    DMA1_Channel6->CCR = 0;
    DMA1->IFCR = DMA_IFCR_CGIF6;
    DMA1_Channel6->CPAR = cpar;
    DMA1_Channel6->CMAR = cmar;
    DMA1_Channel6->CNDTR = cndtr;
    DMA1_Channel6->CCR = ccr;
    MODIFY_REG(SYSCFG->CFGR4, SYSCFG_CFGR4_DMA6_MAP, remap);
    USART3->BRR = brr;
    USART3->CR2 = cr2;
    USART3->CR3 = cr3;
    USART3->CR1 = cr1;
    for (unsigned i = 1; i < sizeof(pin_registers); ++i)
        MODIFY_REG(*pin_register(i), pin_masks[i], pins_before[i]);
    MODIFY_REG(*pin_register(0), pin_masks[0], pins_before[0]);
    if (!clock_was_on)
        LL_APB1_GRP1_DisableClock(LL_APB1_GRP1_PERIPH_USART3);
    BK4819_K10BluetoothPower(false);
    K10_CPS_Reset(&cps, K10_BT_OFF);
}

enum K10_BT_State K10_Bluetooth_State(void)
{
    return cps.bluetooth;
}

const char *K10_Bluetooth_Version(void)
{
    return cps.module_version;
}

#ifdef K10PRO_TX
bool K10_Bluetooth_HasInput(void)
{
    if (!cps.bluetooth)
        return false;
    const unsigned left = DMA1_Channel6->CNDTR;
    return left > RING || (RING - left) % RING != tail || (DMA1->ISR & (DMA_ISR_TCIF6 | DMA_ISR_TEIF6));
}
#endif

bool K10_Bluetooth_Poll(void)
{
    if (!cps.bluetooth)
        return false;
    const uint32_t status = USART3->SR;
    const uint32_t events = DMA1->ISR;
    const unsigned left = DMA1_Channel6->CNDTR;
    if ((events ^ DMA1->ISR) & (DMA_ISR_TCIF6 | DMA_ISR_TEIF6))
        return false;  /* A wrap crossed the count sample. */
    if ((status & 15u) || (events & DMA_ISR_TEIF6) || left > RING) {
        (void)USART3->DR;
        cps.connected = false;
        cps.received = cps.reply_length = 0;
        start_dma();
        return false;
    }
    if (cps.reply_length) {
        if (status & USART_SR_TC) {
            USART3->DR = cps.frame[sent++];
            if (sent == cps.reply_length)
                cps.reply_length = sent = 0;
        }
        return false;
    }
    const unsigned head = (RING - left) % RING;
    DMA1->IFCR = DMA_IFCR_CGIF6;
    if ((events & DMA_ISR_TCIF6) && head >= tail) {
        cps.connected = false;
        cps.received = 0;
        tail = head;
        return false;
    }
    const unsigned previous = cps.bluetooth;
    while (tail != head && !cps.reply_length) {
        K10_CPS_Receive(&cps, incoming[tail]);
        tail = (tail + 1u) % RING;
    }
#ifdef K10PRO_APRS_NOTIFICATIONS
    /* Phone requests keep priority. A live report must not replace an
     * incoming partial frame or a pending response. */
    if (cps.bluetooth != K10_BT_LINKED) {
        aprs_length = 0;
    } else if (aprs_length && !cps.received && !cps.reply_length) {
        K10_CPS_ReportAprs(&cps, aprs_packet, aprs_length);
        aprs_length = 0;
    }
#endif
    return cps.bluetooth != previous || cps.reply_length;
}
