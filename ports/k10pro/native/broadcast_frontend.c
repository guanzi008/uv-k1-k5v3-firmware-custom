/* SPDX-License-Identifier: Apache-2.0
 * K10 Pro broadcast arbitration. A failed stop never authorizes the other
 * analog source. The first acquisition synchronizes external chip state;
 * an MCU reset alone does not reset either receiver. */
#include "broadcast_frontend.h"
#include "receive_board.h"
#if K10_FEATURE_BK1080
#include "bk1080.h"
#endif
#if K10_FEATURE_SI4732
#include "broadcast.h"
#include "k10/si4732.h"
#endif

#if K10_HAS_FM_RADIO
static enum broadcast_chip selected;
static uint8_t synchronized;

enum broadcast_chip broadcast_frontend_current(void)
{
    return selected;
}

bool broadcast_frontend_is_bk(void)
{
#if K10_FEATURE_BK1080 && K10_FEATURE_SI4732
    return selected == BROADCAST_CHIP_BK1080;
#else
    return K10_FEATURE_BK1080;
#endif
}

#if K10_FEATURE_BK1080
static bool quiet_bk(void)
{
    if (!(synchronized & 1u)) {
        /* Probe reads the chip ID and shuts it down without a POWER_UP. */
        if (!bk1080_probe() || !bk1080_power_down())
            return false;
        synchronized |= 1u;
    }
    return bk1080_power_down();
}
#endif

#if K10_FEATURE_SI4732
static bool quiet_si(void)
{
    if (!(synchronized & 2u)) {
        if (!si4732_sync_power_down())
            return false;
        synchronized |= 2u;
    }
    return si4732_power_down();
}
#endif

bool broadcast_frontend_power_down(void)
{
    bk4829_set_audio_gate(false);
    bool off = true;
    /* Evaluate both even after one fails. No flash write, resource load, or
     * unbounded wait is permitted on the PB7 best-effort shutdown path. */
#if K10_FEATURE_BK1080
    if (!quiet_bk())
        off = false;
#endif
#if K10_FEATURE_SI4732
    if (!quiet_si())
        off = false;
#endif
    if (off)
        selected = BROADCAST_CHIP_NONE;
    return off;
}

bool broadcast_frontend_si_prepare(void)
{
#if K10_FEATURE_SI4732
    bk4829_set_audio_gate(false);
#if K10_FEATURE_BK1080
    if (!quiet_bk())
        return false;
#endif
    if (!quiet_si() || !si4732_init())
        return false;
    selected = BROADCAST_CHIP_SI4732;
    return true;
#else
    return false;
#endif
}

bool broadcast_frontend_fm_prepare(void)
{
    bk4829_set_audio_gate(false);
#if K10_FEATURE_SI4732
    if (!quiet_si())
        return false;
#endif
#if K10_FEATURE_BK1080
    bool known_off = (synchronized & 1u) != 0;
    if (bk1080_probe()) {
        synchronized |= 1u;
        selected = BROADCAST_CHIP_BK1080;
        return true;
    }
    /* Only a previously synchronized, stopped chip may fall back. A first
     * probe failure is unknown external state, not a different board type. */
    if (!known_off || !bk1080_power_down())
        return false;
    synchronized |= 1u;
#endif
#if K10_FEATURE_SI4732
    return broadcast_frontend_si_prepare() &&
           si4732_fm_setup(broadcast_reference_clock());
#else
    return false;
#endif
}

bool broadcast_frontend_fm_tune(uint16_t frequency)
{
#if K10_FEATURE_BK1080
    if (broadcast_frontend_is_bk())
        return bk1080_tune(frequency);
#endif
#if K10_FEATURE_SI4732
    if (selected == BROADCAST_CHIP_SI4732)
        return si4732_fm_listen_tune(frequency);
#endif
    (void)frequency;
    return false;
}
#endif
