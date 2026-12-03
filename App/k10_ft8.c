/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_ft8.h"

#include <string.h>

#include "board.h"
#include "driver/gpio.h"
#include "driver/keyboard.h"
#include "k10_audio.h"
#include "k10_broadcast.h"
#include "k10_decode_source.h"
#include "k10_gnss.h"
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
    status = K10_DecodeSourceOpen(true, 0);
    if (status)
        return false;

    own_gnss = !K10_GNSS_Enabled();
    if (own_gnss && !K10_GNSS_Start()) {
        K10_DecodeSourceClose();
        status = "定位不可用";
        return false;
    }
    next_slot = count = 0;
    capturing = false;
    active = true;
    status = "等待授时";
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
    K10_DecodeSourceClose();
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
    /* The tuner patch may complete after the last RMC arrival. Account for
     * that delay before opening the slot. A later slot still needs fresh UTC. */
    if (phase + K10_GNSS_FixAge() * 0.001 > 0.4) {
        next_slot = slot + 1u;
        return false;
    }
    next_slot = slot + 1u;
    if (!ft8_rx_begin(&decoder, first_bin) || K10_Audio_Active() || !K10_Audio_Start()) {
        status = "采样不可用";
        return true;
    }
    capturing = true;
    last_block = now;
    status = "采样中";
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
    const enum K10_DecodeInput source = K10_DecodeSourceState();
    if (source == K10_DECODE_LOST) {
        K10_FT8_Stop();
        status = "音源中断";
        return true;
    }
    if (source == K10_DECODE_WAITING)
        return false;
    const uint32_t now = SCHEDULER_GetTick10ms();
    if (!capturing)
        return check_slot(now);

    int16_t samples[K10_AUDIO_SAMPLES];
    const int size = K10_Audio_Take(samples);
    if (size < 0 || (!size && now - last_block >= 10u)) {
        K10_Audio_Stop();
        capturing = false;
        status = size < 0 ? "采样溢出" : "未采到音频";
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
    status = count ? "译码成功" : "未检出信号";
    return true;
}

bool K10_FT8_Active(void) { return active; }
unsigned K10_FT8_Bin(void) { return first_bin; }
const char *K10_FT8_Status(void)
{
    if (active && K10_DecodeSourceState() == K10_DECODE_WAITING)
        return K10_Broadcast_Status();
    return status ? status : "关";
}
const char *K10_FT8_Message(unsigned index) { return index < count ? messages[index] : NULL; }

void K10_FT8_SetBin(unsigned bin)
{
    if (!capturing && bin >= FT8_RX_MIN_FIRST_BIN && bin <= FT8_RX_MAX_FIRST_BIN)
        first_bin = bin;
}
