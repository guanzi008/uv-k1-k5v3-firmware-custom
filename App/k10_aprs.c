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
#ifdef K10PRO_APRS_NOTIFICATIONS
#include "k10_bluetooth.h"
#endif
#include "k10_broadcast.h"
#include "k10_channels.h"
#include "k10_cw.h"
#include "k10_rx.h"
#include "k10_tx.h"
#include "radio.h"
#include "scheduler.h"
#include "ui/ui.h"
#ifdef K10PRO_APRS_REPLY
#include "k10_aprs_reply.h"
#endif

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
        return "记录失败";
#endif
    return capturing ? "解码中" : monitor ? "等待接收" : "关";
}

#ifdef K10PRO_APRS_HISTORY
static bool is_receipt(const uint8_t *text, unsigned length)
{
    return length >= 4 && aprs_message_number(text + 3, length - 3) &&
           (!memcmp(text, "ack", 3)
#ifdef K10PRO_APRS_REPLY
            || !memcmp(text, "rej", 3)
#endif
           );
}

static void queue_history(const struct aprs_packet *packet, unsigned length)
{
    enum aprs_history ring = APRS_REPORTS;
    const uint8_t *info = decoder.frame + packet->info_offset;
    const unsigned size = length - 2u - packet->info_offset;
    if (packet->kind == 2) {
        if (!aprs_message_for_local(info, size))
            return;
        if (is_receipt(info + 11, size - 11)) {
#ifdef K10PRO_APRS_REPLY
            K10_APRS_ReceiveReceipt(packet->sender, info, size);
#endif
            return;
        }
        ring = APRS_INBOX;
    }
    const unsigned depth = aprs_history_queue(ring, packet->sender, packet->kind, decoder.frame, length);
    if (!depth)
        log_error = true;
#ifdef K10PRO_APRS_REPLY
    else if (ring == APRS_INBOX)
        K10_APRS_QueueReply(packet, info, size, depth, last_packet);
#endif
}
#endif

bool K10_APRS_Poll(bool in_menu)
{
    if (monitor && (!in_menu || GPIO_IsPttPressed()))
        K10_APRS_SetMonitor(false);

    const uint32_t now = SCHEDULER_GetTick10ms();
    const bool carrier = K10_RX_CarrierPresent();
    const bool background = gScreenToDisplay == DISPLAY_MAIN &&
                            (gRxVfo->StockSignaling & K10_SIGNAL_APRS);
    const bool available = gCurrentFunction != FUNCTION_TRANSMIT &&
                           !GPIO_IsPttPressed() && gRxVfo->Modulation == MODULATION_FM &&
                           K10_RX_IsTuned() && !K10_CW_Active() && !K10_Broadcast_Active() &&
                           gScanStateDir == SCAN_OFF && !gCssBackgroundScan && !SCANNER_IsScanning();
    const bool was_capturing = capturing;
    const bool receiving = available && (monitor || (background && carrier));
    if (!receiving)
        K10_APRS_StopCapture();

#ifdef K10PRO_APRS_REPLY
    const bool reply_due = K10_APRS_ReplyDue(now, available && (monitor || background), carrier);
    const bool delivery_due = K10_APRS_DeliveryDue(now);
#endif
#ifdef K10PRO_APRS_HISTORY
    if (aprs_history_pending() && !carrier && !GPIO_IsPttPressed() && !BOARD_PowerSenseResetPending() &&
        (!capturing || now - last_packet >= HISTORY_IDLE_TICKS)) {
        if (capturing)
            K10_APRS_StopCapture();
        if (!K10_Audio_Active()) {
            log_error = !aprs_history_flush();
#ifdef K10PRO_APRS_REPLY
            K10_APRS_ReplyHistoryResult(!log_error);
#endif
            return true;
        }
    }
#endif
#ifdef K10PRO_APRS_REPLY
    if (reply_due) {
        K10_APRS_StopCapture();
        K10_APRS_SendReply();
        return true;
    }
    if (delivery_due && !carrier && !GPIO_IsPttPressed()) {
        K10_APRS_StopCapture();
        if (K10_TX_RetryMessage())
            return true;
    }
#endif
    if (!receiving)
        return was_capturing;
    if (fault)
        return false;

    if (!capturing) {
        if (K10_Audio_Active())
            return false;
        if (!K10_Audio_Start()) {
            fault = true;
            error = "采样不可用";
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
        error = count < 0 ? "采样溢出" : "未采到音频";
        return true;
    }
    if (!count)
        return false;
    last_block = now;
    bool changed = false;
    struct aprs_packet packet;
    for (int i = 0; i < count; ++i) {
        const unsigned length = aprs_receive_sample(&decoder, samples[i], &packet);
#ifdef K10PRO_APRS_NOTIFICATIONS
        /* Stock 8.01.49 forwards the valid frame before applying the
         * on-radio category filter, with the FCS already removed. */
        if (length)
            K10_Bluetooth_ReportAprs(decoder.frame, length - 2u);
#endif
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
