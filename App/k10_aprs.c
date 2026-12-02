/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_aprs.h"

#include <string.h>

#include "app/chFrScanner.h"
#include "app/scanner.h"
#include "driver/gpio.h"
#include "driver/py25q16.h"
#include "functions.h"
#include "k10_audio.h"
#include "k10_broadcast.h"
#include "k10_channels.h"
#include "k10_cw.h"
#include "k10_rx.h"
#include "radio.h"
#include "scheduler.h"
#include "ui/ui.h"

enum { RECEIVE_TIMEOUT = 10 };

static struct aprs_demodulator decoder;
static struct aprs_packet last;
static bool monitor, capturing, fault;
static uint8_t filter;
static uint32_t last_block;
static const char *error;

void K10_APRS_StopCapture(void)
{
    if (capturing)
        K10_Audio_Stop();
    capturing = fault = false;
}

void K10_APRS_SetMonitor(bool enabled)
{
    monitor = enabled;
    K10_APRS_StopCapture();
    error = NULL;
}

bool K10_APRS_Monitor(void) { return monitor; }
bool K10_APRS_Capturing(void) { return capturing; }
const struct aprs_packet *K10_APRS_LastPacket(void) { return last.sender[0] ? &last : NULL; }

const char *K10_APRS_Status(void)
{
    if (error)
        return error;
    return capturing ? "LISTENING" : monitor ? "WAIT RX" : "OFF";
}

bool K10_APRS_Poll(bool in_menu)
{
    if (monitor && (!in_menu || GPIO_IsPttPressed()))
        K10_APRS_SetMonitor(false);

    const bool background = gScreenToDisplay == DISPLAY_MAIN &&
                            (gRxVfo->StockSignaling & K10_SIGNAL_APRS) && K10_RX_CarrierPresent();
    const bool available = gCurrentFunction != FUNCTION_TRANSMIT &&
                           !GPIO_IsPttPressed() && gRxVfo->Modulation == MODULATION_FM &&
                           K10_RX_IsTuned() && !K10_CW_Active() && !K10_Broadcast_Active() &&
                           gScanStateDir == SCAN_OFF && !gCssBackgroundScan && !SCANNER_IsScanning();
    if (!available || (!monitor && !background)) {
        const bool changed = capturing;
        K10_APRS_StopCapture();
        return changed;
    }
    if (fault)
        return false;

    const uint32_t now = SCHEDULER_GetTick10ms();
    if (!capturing) {
        if (K10_Audio_Active())
            return false;
        if (!K10_Audio_Start()) {
            fault = true;
            error = "ADC UNAVAILABLE";
            return true;
        }
        memset(&decoder, 0, sizeof(decoder));
        PY25Q16_ReadBuffer(0x1e007u, &filter, 1);
        capturing = true;
        last_block = now;
        error = NULL;
        return true;
    }

    int16_t samples[K10_AUDIO_SAMPLES];
    const int count = K10_Audio_Take(samples);
    if (count < 0 || (!count && now - last_block >= RECEIVE_TIMEOUT)) {
        K10_APRS_StopCapture();
        fault = true;
        error = count < 0 ? "DMA OVERRUN" : "ADC NO SAMPLES";
        return true;
    }
    if (!count)
        return false;
    last_block = now;
    bool changed = false;
    struct aprs_packet packet;
    for (int i = 0; i < count; ++i) {
        if (aprs_receive_sample(&decoder, samples[i], &packet) && packet.kind < 8 &&
            (filter & (1u << packet.kind))) {
            last = packet;
            changed = true;
        }
    }
    return changed;
}
