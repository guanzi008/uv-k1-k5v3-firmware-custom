/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_ft8.h"

#include <string.h>

#include "app/chFrScanner.h"
#include "app/scanner.h"
#include "audio.h"
#include "board.h"
#include "driver/gpio.h"
#include "driver/keyboard.h"
#include "functions.h"
#include "k10_audio.h"
#include "k10_broadcast.h"
#include "k10_cw.h"
#include "k10_gnss.h"
#include "k10_rx.h"
#include "misc.h"
#include "scheduler.h"

static struct ft8_rx decoder;
static char messages[2][35];
static unsigned count, first_bin = 192;
static uint32_t next_slot, last_block;
static bool active, capturing, own_gnss;
static const char *status;

bool K10_FT8_Start(void)
{
    if (active)
        return true;
    status = "RECEIVER BUSY";
    if (gCurrentFunction == FUNCTION_TRANSMIT || gMonitor || gScanStateDir != SCAN_OFF ||
        gCssBackgroundScan || SCANNER_IsScanning() || K10_Broadcast_Active() || K10_CW_Active() ||
        K10_Audio_Active() || GPIO_IsPttPressed())
        return false;

    own_gnss = !K10_GNSS_Enabled();
    if (own_gnss && !K10_GNSS_Start()) {
        status = "GPS UNAVAILABLE";
        return false;
    }
    AUDIO_AudioPathOff();
    gEnableSpeaker = false;
    VFO_Info_t settings = *gRxVfo;
    settings.Modulation = MODULATION_USB;
    settings.SquelchLevel = 0;
    settings.StockSignaling = 0;
    K10_RX_Configure(&settings);
    if (!K10_RX_IsTuned()) {
        if (own_gnss)
            K10_GNSS_Stop();
        RADIO_SetupRegisters(true);
        status = "TUNE ERROR";
        return false;
    }
    BK4819_WriteRegister(BK4819_REG_3F, 0);
    next_slot = count = 0;
    capturing = false;
    active = true;
    status = "WAIT UTC";
    FUNCTION_Init();
    FUNCTION_Select(FUNCTION_FOREGROUND);
    return true;
}

void K10_FT8_Stop(void)
{
    if (!active)
        return;
    if (capturing)
        K10_Audio_Stop();
    active = capturing = false;
    if (own_gnss)
        K10_GNSS_Stop();
    status = NULL;
    RADIO_SetupRegisters(true);
}

static void message(void *context, const struct ft8_rx_message *decoded)
{
    (void)context;
    if (count < ARRAY_SIZE(messages)) {
        memcpy(messages[count], decoded->text, sizeof(messages[count]));
        messages[count][sizeof(messages[count]) - 1] = 0;
        ++count;
    }
}

static bool service(void *context)
{
    (void)context;
    K10_GNSS_Poll();
    return GPIO_IsPttPressed() || BOARD_PowerSenseResetPending() || KEYBOARD_Poll() == KEY_EXIT;
}

static bool check_slot(uint32_t now)
{
    struct gnss_fix fix;
    if (!K10_GNSS_Fix(&fix))
        return false;
    const uint32_t slot = fix.utc_s / 15.0;
    if (slot < next_slot)
        return false;
    const double phase = fix.utc_s - (double)slot * 15.0;
    if (phase > 0.4) {
        next_slot = slot + 1u;
        return false;
    }
    next_slot = slot + 1u;
    if (!ft8_rx_begin(&decoder, first_bin) || K10_Audio_Active() || !K10_Audio_Start()) {
        status = "ADC UNAVAILABLE";
        return true;
    }
    capturing = true;
    last_block = now;
    status = "CAPTURING";
    return true;
}

bool K10_FT8_Poll(void)
{
    if (!active)
        return false;
    if (GPIO_IsPttPressed()) {
        K10_FT8_Stop();
        return true;
    }
    const uint32_t now = SCHEDULER_GetTick10ms();
    if (!capturing)
        return check_slot(now);

    int16_t samples[K10_AUDIO_SAMPLES];
    const int size = K10_Audio_Take(samples);
    if (size < 0 || (!size && now - last_block >= 10u)) {
        K10_Audio_Stop();
        capturing = false;
        status = size < 0 ? "DMA OVERRUN" : "ADC NO SAMPLES";
        return true;
    }
    if (!size)
        return false;
    last_block = now;
    ft8_rx_feed(&decoder, samples, size);
    if (decoder.total != FT8_RX_SLOT_SAMPLES)
        return false;

    K10_Audio_Stop();
    capturing = false;
    count = 0;
    if (!ft8_rx_decode_serviced(&decoder, message, NULL, service, NULL, NULL)) {
        K10_FT8_Stop();
        return true;
    }
    status = count ? "DECODED" : "NO MESSAGES";
    return true;
}

bool K10_FT8_Active(void) { return active; }
unsigned K10_FT8_Bin(void) { return first_bin; }
const char *K10_FT8_Status(void) { return status ? status : "OFF"; }
const char *K10_FT8_Message(unsigned index) { return index < count ? messages[index] : NULL; }

void K10_FT8_SetBin(unsigned bin)
{
    if (!capturing && bin >= FT8_RX_MIN_FIRST_BIN && bin <= FT8_RX_MAX_FIRST_BIN)
        first_bin = bin;
}
