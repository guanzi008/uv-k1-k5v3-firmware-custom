/* SPDX-License-Identifier: MIT */
#include "bridge.h"
#include "k10/board.h"
#include "k10/hal.h"
#include "k10/mmio.h"
#ifndef K10_ENABLE_RF_PROBE
#define K10_ENABLE_RF_PROBE 0
#endif
#if K10_ENABLE_RF_PROBE != 0 && K10_ENABLE_RF_PROBE != 1
#error "RF probe must be 0 or 1"
#endif

#if K10_ENABLE_RF_PROBE
#define GPIO_MODER 0x00u
#define GPIO_OTYPER 0x04u
#define GPIO_SPEED 0x08u
#define GPIO_PULL 0x0cu
#define GPIO_IDR 0x10u
#define GPIO_BSRR 0x18u
#define GPIO_BRR 0x28u
static void level(void *p,enum k10_rf_pin pin,bool high)
{
    (void)p;
    mmio_write32(K10_GPIOF_BASE+(high?GPIO_BSRR:GPIO_BRR),1u<<(unsigned)pin);
}
static void output(void *p,bool out)
{
    (void)p;
    mmio_modify32(K10_GPIOF_BASE+GPIO_MODER,3u<<12,out?1u<<12:0u);
}
static bool sample(void *p)
{
    (void)p;return (mmio_read32(K10_GPIOF_BASE+GPIO_IDR)&(1u<<6))!=0;
}
static void delay(void *p){(void)p;hal_delay_us(2u);}
#endif

bool k10_rf_probe(uint8_t reg,uint16_t *out)
{
#if K10_ENABLE_RF_PROBE
    /* Only the three reviewed read-only metric addresses. */
    if(!out||(reg!=0x67u&&reg!=0x65u&&reg!=0x63u)||!hal_clock_known())return false;
    static bool configured;
    if(!configured){
    const uint32_t pins=(1u<<5)|(1u<<6)|(1u<<9);
    const uint32_t modes=(3u<<10)|(3u<<12)|(3u<<18);
    const uint32_t outputs=(1u<<10)|(1u<<12)|(1u<<18);
    mmio_modify32(K10_RCC_BASE+0x34u,0,1u<<5);
    (void)mmio_read32(K10_RCC_BASE+0x34u);
    mmio_write32(K10_GPIOF_BASE+GPIO_BSRR,pins);
    mmio_modify32(K10_GPIOF_BASE+GPIO_OTYPER,pins,0);
    mmio_modify32(K10_GPIOF_BASE+GPIO_SPEED,modes,0);
    mmio_modify32(K10_GPIOF_BASE+GPIO_PULL,modes,0);
    mmio_modify32(K10_GPIOF_BASE+GPIO_MODER,modes,outputs);
    configured=true;
    }
    const struct k10_rf_io io={0,level,output,sample,delay};
    return k10_rf_read(&io,reg,out);
#else
    (void)reg;(void)out;return false;
#endif
}
