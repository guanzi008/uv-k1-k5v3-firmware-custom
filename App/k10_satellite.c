/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_satellite.h"

#include <string.h>

#include "app/chFrScanner.h"
#include "app/scanner.h"
#include "audio.h"
#include "driver/gpio.h"
#include "driver/py25q16.h"
#include "functions.h"
#include "k10/satellite/doppler-orbit.h"
#include "k10_audio.h"
#include "k10_broadcast.h"
#include "k10_cw.h"
#include "k10_gnss.h"
#include "k10_rx.h"
#include "misc.h"
#include "scheduler.h"

static struct doppler_orbit orbit;
static struct doppler_state state;
static struct doppler_look look;
static struct gnss_fix observer;
static uint32_t nominal, tuned, updated_at, observed_at;
static bool active, observing, visible, own_gnss;
static const char *status;

static bool load_profile(void)
{
    uint8_t profile[148];
    uint32_t units;
    PY25Q16_ReadBuffer(0x0bff00u, profile, sizeof(profile));
    if (memcmp(profile, "KDP1", 4))
        return false;
    memcpy(&units, profile + 4, sizeof(units));
    if (RX_freq_check(units))
        return false;
    char *line1 = (char *)profile + 8;
    char *line2 = line1 + 70;
    line1[69] = line2[69] = 0;
    struct doppler_satellite elements;
    if (!doppler_read_tle(line1, line2, &elements) || !doppler_prepare_orbit(&elements, &orbit))
        return false;
    nominal = units;
    return true;
}

static bool tune(uint32_t frequency)
{
    VFO_Info_t settings = *gRxVfo;
    FREQ_Config_t config = {.Frequency = frequency};
    settings.pRX = settings.pTX = &config;
    settings.StockSignaling = 0;
    if (settings.Modulation != MODULATION_FM)
        settings.Modulation = MODULATION_USB;
    AUDIO_AudioPathOff();
    gEnableSpeaker = false;
    K10_RX_Configure(&settings);
    if (!K10_RX_IsTuned())
        return false;
    tuned = frequency;
    FUNCTION_Init();
    FUNCTION_Select(FUNCTION_FOREGROUND);
    return true;
}

bool K10_Sat_Start(void)
{
    if (active)
        return true;
    status = "RECEIVER BUSY";
    if (gCurrentFunction == FUNCTION_TRANSMIT || gMonitor || gScanStateDir != SCAN_OFF ||
        gCssBackgroundScan || SCANNER_IsScanning() || K10_Broadcast_Active() ||
        K10_CW_Active() || K10_Audio_Active() || GPIO_IsPttPressed())
        return false;
    status = "CHECK KDP1";
    if (!load_profile())
        return false;
    own_gnss = !K10_GNSS_Enabled();
    if (own_gnss && !K10_GNSS_Start()) {
        status = "GPS UNAVAILABLE";
        return false;
    }
    active = true;
    if (!tune(nominal)) {
        K10_Sat_Stop();
        status = "TUNE ERROR";
        return false;
    }
    observing = visible = false;
    updated_at = SCHEDULER_GetTick10ms() - 100u;
    status = "WAIT GPS";
    return true;
}

void K10_Sat_Stop(void)
{
    if (!active)
        return;
    active = observing = visible = false;
    if (own_gnss)
        K10_GNSS_Stop();
    status = NULL;
    RADIO_SetupRegisters(true);
}

bool K10_Sat_Poll(void)
{
    if (!active)
        return false;
    if (GPIO_IsPttPressed()) {
        K10_Sat_Stop();
        return true;
    }
    const uint32_t now = SCHEDULER_GetTick10ms();
    uint32_t frequency = nominal;
    if (!observing) {
        if (now - updated_at < 100u)
            return false;
        updated_at = now;
        if (!K10_GNSS_Fix(&observer)) {
            visible = false;
            status = "WAIT GPS";
        } else if (doppler_propagate(&orbit, &observer, &state)) {
            observed_at = now;
            observing = true;
            return false;
        } else {
            visible = false;
            status = "CHECK TLE";
        }
    } else {
        observing = false;
        struct gnss_fix latest;
        visible = now - observed_at <= 300u && K10_GNSS_Fix(&latest) &&
                  doppler_observe(&state, &observer, nominal * 10u, &look);
        if (!visible) {
            status = "CHECK TLE";
        } else if (look.element_age_days <= -1 || look.element_age_days >= 14) {
            status = "TLE OUT OF DATE";
        } else if (look.elevation_deg <= 0) {
            status = "BELOW HORIZON";
        } else {
            const uint32_t corrected = (look.receive_hz + 5u) / 10u;
            if (!RX_freq_check(corrected)) {
                frequency = corrected;
                status = "TRACKING";
            } else {
                status = "RX LIMIT";
            }
        }
    }
    if ((frequency != tuned || !K10_RX_IsTuned()) && !tune(frequency)) {
        K10_Sat_Stop();
        status = "TUNE ERROR";
    }
    return true;
}

bool K10_Sat_Active(void) { return active; }
const struct doppler_look *K10_Sat_Look(void) { return visible ? &look : NULL; }
const char *K10_Sat_Status(void) { return status ? status : "OFF"; }
