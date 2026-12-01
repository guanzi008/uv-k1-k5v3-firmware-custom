/* SPDX-License-Identifier: Apache-2.0
 * Check externally visible handoff ordering and failures with two independent
 * powered-device models. Run each named fixture in a fresh process. */
#include "broadcast_frontend.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static bool bk_present = true, si_present = true;
static bool bk_on, si_on, gate = true, bk_stop_fault, si_stop_fault;
static unsigned bk_probes, si_starts, si_stops, bk_stops;

void bk4829_set_audio_gate(bool enabled) { gate = enabled; }
bool bk1080_power_down(void)
{
    ++bk_stops;
    if (bk_on && bk_stop_fault)
        return false;
    bk_on = false;
    return true;
}
bool bk1080_probe(void)
{
    ++bk_probes;
    assert(!gate);
    return bk_present && bk1080_power_down();
}
bool bk1080_tune(uint16_t frequency)
{
    assert(frequency >= 7600 && frequency <= 10800);
    assert(!gate && !si_on);
    bk_on = bk_present;
    return bk_on;
}
bool si4732_power_down(void)
{
    ++si_stops;
    if (si_on && si_stop_fault)
        return false;
    si_on = false;
    return true;
}
bool si4732_sync_power_down(void)
{
    assert(!gate);
    return si_present && si4732_power_down();
}
bool si4732_init(void)
{
    ++si_starts;
    assert(!gate && !bk_on);
    si_on = si_present;
    return si_on;
}
uint16_t broadcast_reference_clock(void) { return 32768; }
bool si4732_fm_setup(uint16_t clock)
{
    assert(clock == 32768 && si_on && !bk_on);
    return true;
}
bool si4732_fm_listen_tune(uint16_t frequency)
{
    assert(frequency == 9650 && !gate && !bk_on && si_on);
    return true;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    const char *name = argv[1];
    if (!strcmp(name, "warm-fm")) {
        /* External state can survive loss of all MCU BSS. */
        bk_on = si_on = true;
        assert(broadcast_frontend_fm_prepare());
        assert(!bk_on && !si_on && broadcast_frontend_is_bk());
        assert(broadcast_frontend_fm_tune(9650));
        assert(bk_on && !si_on && !si_starts);
    } else if (!strcmp(name, "warm-si")) {
        bk_on = si_on = true;
        assert(broadcast_frontend_si_prepare());
        assert(!bk_on && si_on && bk_probes == 1);
        assert(broadcast_frontend_current() == BROADCAST_CHIP_SI4732);
    } else if (!strcmp(name, "bk-stop-fault")) {
        assert(broadcast_frontend_fm_prepare());
        assert(broadcast_frontend_fm_tune(9650));
        bk_stop_fault = true;
        unsigned before = si_starts;
        assert(!broadcast_frontend_si_prepare());
        assert(bk_on && !si_on && si_starts == before && !gate);
        bk_stop_fault = false;
        assert(broadcast_frontend_si_prepare());
        assert(!bk_on && si_on);
    } else if (!strcmp(name, "si-stop-fault")) {
        assert(broadcast_frontend_si_prepare());
        si_stop_fault = true;
        unsigned before = bk_probes;
        assert(!broadcast_frontend_fm_prepare());
        assert(si_on && !bk_on && bk_probes == before && !gate);
        si_stop_fault = false;
        assert(broadcast_frontend_fm_prepare());
        assert(broadcast_frontend_fm_tune(9650));
        assert(bk_on && !si_on);
    } else if (!strcmp(name, "missing-bk")) {
        /* A first NACK cannot establish a known-off chip after warm reset. */
        bk_present = false;
        assert(!broadcast_frontend_fm_prepare());
        assert(!broadcast_frontend_si_prepare() && !si_starts);
        bk_present = true;
        assert(broadcast_frontend_si_prepare());
        assert(broadcast_frontend_power_down());
        /* A later loss after a successful shutdown permits ordinary FM to
         * use the other confirmed device without a board-selection setting. */
        bk_present = false;
        assert(broadcast_frontend_fm_prepare());
        assert(broadcast_frontend_current() == BROADCAST_CHIP_SI4732);
        assert(broadcast_frontend_fm_tune(9650));
        assert(si_on && !bk_on);
    } else if (!strcmp(name, "missing-si")) {
        si_present = false;
        assert(!broadcast_frontend_fm_prepare());
        assert(!bk_probes && !bk_on);
        si_present = true;
        assert(broadcast_frontend_power_down());
        si_present = false;
        assert(broadcast_frontend_fm_prepare());
        assert(broadcast_frontend_fm_tune(9650));
        assert(bk_on && !si_on);
        assert(!broadcast_frontend_si_prepare());
        assert(!bk_on && !si_on);
    } else if (!strcmp(name, "shutdown-fault")) {
        bk_on = si_on = bk_stop_fault = true;
        assert(!broadcast_frontend_power_down());
        assert(bk_on && !si_on && !gate && si_stops);
        bk_stop_fault = false;
        assert(broadcast_frontend_power_down());
        assert(!bk_on && !si_on);
        assert(broadcast_frontend_current() == BROADCAST_CHIP_NONE);
    } else if (!strcmp(name, "sync-fault")) {
        si_on = si_stop_fault = true;
        assert(!broadcast_frontend_fm_prepare());
        assert(!bk_probes && !bk_on && si_on);
        si_stop_fault = false;
        assert(broadcast_frontend_fm_prepare());
        assert(broadcast_frontend_fm_tune(9650));
        assert(bk_on && !si_on);
    } else {
        assert(!"unknown fixture");
    }
    assert(broadcast_frontend_power_down());
    assert(!bk_on && !si_on && bk_stops && si_stops && !gate);
    printf("broadcast frontend: %s passed\n", name);
    return 0;
}
