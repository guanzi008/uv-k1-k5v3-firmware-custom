/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_audio.h"

#include "driver/systick.h"
#include "py32f071_ll_bus.h"
#include "py32f071_ll_rcc.h"

static volatile uint16_t dma_samples[2 * K10_AUDIO_SAMPLES];
static bool active, second, fault, timer_clock_on;
static uint32_t adc_cr1, adc_cr2, adc_sqr1, adc_sqr3, adc_smpr2;
static uint32_t timer_cr1, timer_cr2, timer_psc, timer_arr, timer_dier;
static uint32_t dma_ccr, dma_cpar, dma_cmar, dma_cndtr, dma_request;
static int32_t mean_q8;
static unsigned peak;

bool K10_Audio_Start(void)
{
    if (active)
        return true;
    if (!LL_APB1_GRP2_IsEnabledClock(LL_APB1_GRP2_PERIPH_ADC1) ||
        (LL_AHB1_GRP1_IsEnabledClock(LL_AHB1_GRP1_PERIPH_DMA1) && (DMA1_Channel1->CCR & DMA_CCR_EN)))
        return false;
    const uint32_t prescale = LL_RCC_GetAPB1Prescaler() >> RCC_CFGR_PPRE_Pos;
    const uint32_t timer_clock = SystemCoreClock >> (prescale >= 4 ? prescale - 4u : 0u);
    const uint32_t period = (timer_clock + 4000u) / 8000u;
    if (period < 256 || period > 65536)
        return false;
    timer_clock_on = LL_APB1_GRP2_IsEnabledClock(LL_APB1_GRP2_PERIPH_TIM15);
    LL_APB1_GRP2_EnableClock(LL_APB1_GRP2_PERIPH_TIM15);
    if (TIM15->CR1 & TIM_CR1_CEN) {
        if (!timer_clock_on)
            LL_APB1_GRP2_DisableClock(LL_APB1_GRP2_PERIPH_TIM15);
        return false;
    }

    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_DMA1);
    LL_APB1_GRP2_EnableClock(LL_APB1_GRP2_PERIPH_SYSCFG);
    adc_cr1 = ADC1->CR1;
    adc_cr2 = ADC1->CR2;
    adc_sqr1 = ADC1->SQR1;
    adc_sqr3 = ADC1->SQR3;
    adc_smpr2 = ADC1->SMPR2;
    timer_cr1 = TIM15->CR1;
    timer_cr2 = TIM15->CR2;
    timer_psc = TIM15->PSC;
    timer_arr = TIM15->ARR;
    timer_dier = TIM15->DIER;
    dma_ccr = DMA1_Channel1->CCR;
    dma_cpar = DMA1_Channel1->CPAR;
    dma_cmar = DMA1_Channel1->CMAR;
    dma_cndtr = DMA1_Channel1->CNDTR;
    dma_request = SYSCFG->CFGR3 & 0x3fu;

    TIM15->CR1 = TIM15->CR2 = TIM15->DIER = 0;
    TIM15->PSC = 0;
    TIM15->ARR = period - 1u;
    TIM15->EGR = TIM_EGR_UG;
    TIM15->CR2 = 2u << TIM_CR2_MMS_Pos; /* Update event is ADC TRGO. */
    ADC1->CR2 = ADC1->CR1 = ADC1->SR = 0;
    ADC1->SQR1 = 0;
    ADC1->SQR3 = 9; /* PB1 / ADC_IN9; PB0 stays available to the restored battery mode. */
    MODIFY_REG(ADC1->SMPR2, 7u << 27, 5u << 27);
    MODIFY_REG(SYSCFG->CFGR3, 0x3fu, 0); /* ADC request on DMA1 channel 1. */
    DMA1->IFCR = DMA_IFCR_CGIF1;
    DMA1_Channel1->CPAR = (uint32_t)(uintptr_t)&ADC1->DR;
    DMA1_Channel1->CMAR = (uint32_t)(uintptr_t)dma_samples;
    DMA1_Channel1->CNDTR = 2 * K10_AUDIO_SAMPLES;
    DMA1_Channel1->CCR = DMA_CCR_PL_1 | DMA_CCR_MSIZE_0 | DMA_CCR_PSIZE_0 |
                        DMA_CCR_MINC | DMA_CCR_CIRC | DMA_CCR_EN;
    ADC1->CR2 = (1u << 20) | (5u << 17) | (1u << 8) | 1u;
    SYSTICK_DelayUs(20);
    second = fault = false;
    mean_q8 = -1;
    peak = 0;
    active = true;
    TIM15->CR1 = TIM_CR1_CEN;
    return true;
}

void K10_Audio_Stop(void)
{
    if (!active)
        return;
    TIM15->CR1 = TIM15->CR2 = 0;
    ADC1->CR2 = 0;
    DMA1_Channel1->CCR = 0;
    DMA1->IFCR = DMA_IFCR_CGIF1;
    DMA1_Channel1->CPAR = dma_cpar;
    DMA1_Channel1->CMAR = dma_cmar;
    DMA1_Channel1->CNDTR = dma_cndtr;
    MODIFY_REG(SYSCFG->CFGR3, 0x3fu, dma_request);
    DMA1_Channel1->CCR = dma_ccr;
    TIM15->PSC = timer_psc;
    TIM15->ARR = timer_arr;
    TIM15->EGR = TIM_EGR_UG;
    TIM15->SR = 0;
    TIM15->CR2 = timer_cr2;
    TIM15->DIER = timer_dier;
    TIM15->CR1 = timer_cr1;
    if (!timer_clock_on)
        LL_APB1_GRP2_DisableClock(LL_APB1_GRP2_PERIPH_TIM15);
    ADC1->SMPR2 = adc_smpr2;
    ADC1->SQR1 = adc_sqr1;
    ADC1->SQR3 = adc_sqr3;
    ADC1->SR = 0;
    ADC1->CR1 = adc_cr1;
    ADC1->CR2 = adc_cr2;
    active = false;
}

static int lost_samples(void)
{
    K10_Audio_Stop();
    fault = true;
    return -1;
}

int K10_Audio_Take(int16_t samples[K10_AUDIO_SAMPLES])
{
    if (!active)
        return 0;
    const uint32_t expected = second ? DMA_ISR_TCIF1 : DMA_ISR_HTIF1;
    const uint32_t stale = (second ? DMA_ISR_HTIF1 : DMA_ISR_TCIF1) | DMA_ISR_TEIF1;
    const uint32_t flags = DMA1->ISR;
    if (flags & stale)
        return lost_samples();
    if (!(flags & expected))
        return 0;
    DMA1->IFCR = expected;
    const unsigned from = second ? K10_AUDIO_SAMPLES : 0;
    for (unsigned i = 0; i < K10_AUDIO_SAMPLES; ++i) {
        const int32_t sample = (dma_samples[from + i] & 0xfffu) << 8;
        if (mean_q8 < 0)
            mean_q8 = sample;
        const int32_t difference = sample - mean_q8;
        mean_q8 += difference >> 9;
        const int32_t scaled = difference >> 4;
        samples[i] = scaled > INT16_MAX ? INT16_MAX : scaled < INT16_MIN ? INT16_MIN : scaled;
    }
    if (DMA1->ISR & stale)
        return lost_samples();
    second = !second;
    return K10_AUDIO_SAMPLES;
}

bool K10_Audio_Poll(void)
{
    if (!active)
        return false;
    int16_t samples[K10_AUDIO_SAMPLES];
    const int count = K10_Audio_Take(samples);
    if (count <= 0)
        return count < 0;
    peak = 0;
    for (unsigned i = 0; i < K10_AUDIO_SAMPLES; ++i) {
        const int sample = samples[i];
        const unsigned level = sample < 0 ? -sample : sample;
        if (level > peak)
            peak = level;
    }
    return true;
}

bool K10_Audio_Active(void) { return active; }
bool K10_Audio_Fault(void) { return fault; }
unsigned K10_Audio_Peak(void) { return peak; }
