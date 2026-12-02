/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_aprs.h"

#include <string.h>

#include "app/chFrScanner.h"
#include "app/scanner.h"
#include "board.h"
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
#ifdef K10PRO_APRS_HISTORY
enum { HISTORY_IDLE_TICKS = 12 };
static bool log_error;
static uint32_t last_packet;
#endif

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
#ifdef K10PRO_APRS_HISTORY
    log_error = false;
#endif
}

bool K10_APRS_Monitor(void) { return monitor; }
bool K10_APRS_Capturing(void) { return capturing; }
const struct aprs_packet *K10_APRS_LastPacket(void) { return last.sender[0] ? &last : NULL; }

const char *K10_APRS_Status(void)
{
    if (error)
        return error;
#ifdef K10PRO_APRS_HISTORY
    if (log_error)
        return "LOG FAILED";
#endif
    return capturing ? "LISTENING" : monitor ? "WAIT RX" : "OFF";
}

#ifdef K10PRO_APRS_HISTORY
static bool is_receipt(const uint8_t *text, unsigned length)
{
    if (length < 4 || length > 8 || (memcmp(text, "ack", 3) && memcmp(text, "rej", 3)))
        return false;
    for (unsigned i = 3; i < length; ++i) {
        const unsigned c = text[i];
        if ((c < '0' || c > '9') && (c < 'A' || c > 'Z') && (c < 'a' || c > 'z'))
            return false;
    }
    return true;
}

static void queue_history(const struct aprs_packet *packet, unsigned length)
{
    enum aprs_history ring = APRS_REPORTS;
    if (packet->kind == 2) {
        const uint8_t *info = decoder.frame + packet->info_offset;
        const unsigned size = length - 2u - packet->info_offset;
        if (!aprs_message_for_local(info, size) || is_receipt(info + 11, size - 11))
            return;
        ring = APRS_INBOX;
    }
    if (!aprs_history_queue(ring, packet->sender, packet->kind, decoder.frame, length))
        log_error = true;
}
#endif

bool K10_APRS_Poll(bool in_menu)
{
    if (monitor && (!in_menu || GPIO_IsPttPressed()))
        K10_APRS_SetMonitor(false);

    const uint32_t now = SCHEDULER_GetTick10ms();
    const bool carrier = K10_RX_CarrierPresent();
    const bool background = gScreenToDisplay == DISPLAY_MAIN &&
                            (gRxVfo->StockSignaling & K10_SIGNAL_APRS) && carrier;
    const bool available = gCurrentFunction != FUNCTION_TRANSMIT &&
                           !GPIO_IsPttPressed() && gRxVfo->Modulation == MODULATION_FM &&
                           K10_RX_IsTuned() && !K10_CW_Active() && !K10_Broadcast_Active() &&
                           gScanStateDir == SCAN_OFF && !gCssBackgroundScan && !SCANNER_IsScanning();
    const bool was_capturing = capturing;
    if (!available || (!monitor && !background))
        K10_APRS_StopCapture();

#ifdef K10PRO_APRS_HISTORY
    if (aprs_history_pending() && !carrier && !GPIO_IsPttPressed() && !BOARD_PowerSenseResetPending() &&
        (!capturing || now - last_packet >= HISTORY_IDLE_TICKS)) {
        if (capturing)
            K10_APRS_StopCapture();
        if (!K10_Audio_Active()) {
            log_error = !aprs_history_flush();
            return true;
        }
    }
#endif
    if (!available || (!monitor && !background))
        return was_capturing;
    if (fault)
        return false;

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
        const unsigned length = aprs_receive_sample(&decoder, samples[i], &packet);
        if (length && packet.kind < 8 &&
            (filter & (1u << packet.kind))) {
            last = packet;
#ifdef K10PRO_APRS_HISTORY
            last_packet = now;
            queue_history(&packet, length);
#endif
            changed = true;
        }
    }
    return changed;
}
