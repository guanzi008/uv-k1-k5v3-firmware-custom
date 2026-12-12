/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_clock.h"

#include <string.h>

#include "external/printf/printf.h"
#include "misc.h"
#include "py32f071_ll_bus.h"
#include "settings.h"

static bool visible;
static enum { CLOCK_INITIAL, CLOCK_LSE, CLOCK_SYNC, CLOCK_READY } state;

bool K10_ClockVisible(void) { return visible; }

void K10_ClockToggle(void)
{
    visible = !visible;
    gUpdateDisplay = true;
}

static bool clock_ready(void)
{
    if (state == CLOCK_READY)
        return true;
    if (state == CLOCK_INITIAL) {
        LL_APB1_GRP1_EnableClock(RCC_APBENR1_PWREN | RCC_APBENR1_RTCAPBEN);
        if ((RCC->BDCR & RCC_BDCR_RTCEN) && (RCC->BDCR & RCC_BDCR_RTCSEL)) {
            state = CLOCK_READY;
            return true;
        }
        state = CLOCK_LSE;
    }
    const uint32_t lock = PWR->CR1 & PWR_CR1_DBP;
    SET_BIT(PWR->CR1, PWR_CR1_DBP);
    if (state == CLOCK_LSE) {
        SET_BIT(RCC->BDCR, RCC_BDCR_LSEON);
        const uint32_t source = RCC->BDCR & RCC_BDCR_RTCSEL;
        if ((RCC->BDCR & RCC_BDCR_LSERDY) && (!source || source == RCC_BDCR_RTCSEL_0)) {
            SET_BIT(RCC->BDCR, RCC_BDCR_RTCSEL_0 | RCC_BDCR_RTCEN);
            CLEAR_BIT(RTC->CRL, RTC_CRL_RSF);
            state = CLOCK_SYNC;
        }
    } else if ((RTC->CRL & (RTC_CRL_RTOFF | RTC_CRL_RSF)) == (RTC_CRL_RTOFF | RTC_CRL_RSF)) {
        SET_BIT(RTC->CRL, RTC_CRL_CNF);
        RTC->PRLH = 0;
        RTC->PRLL = 32767u;
        CLEAR_BIT(RTC->CRL, RTC_CRL_CNF);
        state = CLOCK_READY;
    }
    if (!lock)
        CLEAR_BIT(PWR->CR1, PWR_CR1_DBP);
    return state == CLOCK_READY;
}

bool K10_ClockRead(uint32_t *seconds)
{
    if (!clock_ready())
        return false;
    uint32_t high, low;
    do {
        high = RTC->CNTH & 0xffffu;
        low = RTC->CNTL & 0xffffu;
    } while (high != (RTC->CNTH & 0xffffu));
    *seconds = (high << 16) | low;
    return true;
}

bool K10_ClockText(char text[9])
{
    if (!visible)
        return false;
    uint32_t seconds;
    if (!K10_ClockRead(&seconds)) {
        memcpy(text, "--:--:--", 9);
        return true;
    }
    const uint32_t local = seconds + (gEeprom.K10_TIME_ZONE - 23u) * 1800u;
    sprintf(text, "%02u:%02u:%02u", local / 3600u % 24u, local / 60u % 60u, local % 60u);
    return true;
}
