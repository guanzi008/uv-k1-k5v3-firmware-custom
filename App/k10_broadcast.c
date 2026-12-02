/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_broadcast.h"

#include <stddef.h>

#include "app/chFrScanner.h"
#include "audio.h"
#include "driver/py25q16.h"
#include "functions.h"
#include "k10/si4732/si4732.h"
#include "k10_rx.h"
#include "misc.h"
#ifdef ENABLE_FMRADIO_EMBEDDED
#include "app/fm.h"
#endif

enum { PATCH_BASE = 0xa0000, PATCH_SIZE = 0x3dd8, PATCH_CRC = 0x006b0145 };
enum { STOPPED, CHECKING, LOADING, PLAYING, FAILED };
static const struct band {
    const char *label;
    uint16_t min, max, start;
    enum si4732_demod demodulator;
} bands[] = {
    {"OFF",     0,     0,     0, SI4732_AM},
    {"FM",   6400, 10800,  8750, SI4732_AM},
    {"LW AM", 150,   519,   198, SI4732_AM},
    {"MW AM", 520,  1799,   999, SI4732_AM},
    {"SW AM",1800, 30000,  6000, SI4732_AM},
    {"LSB",   520, 30000,  7100, SI4732_LSB},
    {"USB",   520, 30000, 14200, SI4732_USB},
};
static unsigned selected, frequency, stage, position;
static int bfo;
static uint32_t crc;
static const char *error;

static uint16_t reference_clock(void)
{
    uint8_t bytes[2];
    PY25Q16_ReadBuffer(0x20162u, bytes, sizeof(bytes));
    const uint16_t saved = bytes[0] | (uint16_t)bytes[1] << 8;
    return saved >= 31130u && saved <= 34406u ? saved : 32768u;
}

static void mute(void)
{
    AUDIO_AudioPathOff();
    gEnableSpeaker = false;
}

static void failure(const char *reason)
{
    mute();
    si4732_power_down();
    stage = FAILED;
    error = reason;
    RADIO_SetupRegisters(true);
}

bool K10_Broadcast_Active(void)
{
    return stage == CHECKING || stage == LOADING || stage == PLAYING;
}

void K10_Broadcast_Shutdown(void)
{
    if (K10_Broadcast_Active()) {
        mute();
        si4732_power_down();
    }
    selected = stage = 0;
    error = NULL;
}

void K10_Broadcast_Stop(void)
{
    const bool restore = K10_Broadcast_Active();
    K10_Broadcast_Shutdown();
    if (restore)
        RADIO_SetupRegisters(true);
}

static bool tune(unsigned next)
{
    mute();
    const bool ok = selected == K10_BC_FM ? si4732_fm_listen_tune(next)
                                          : si4732_am_tune(bands[selected].demodulator, next);
    if (!ok || (selected >= K10_BC_LSB && (!si4732_am_filter() || !si4732_bfo(bfo)))) {
        failure("TUNE ERROR");
        return false;
    }
    frequency = next;
    stage = PLAYING;
    AUDIO_AudioPathOn();
    gEnableSpeaker = true;
    return true;
}

bool K10_Broadcast_SetMode(unsigned mode)
{
    if (mode > K10_BC_USB)
        return false;
    if (mode == K10_BC_OFF) {
        K10_Broadcast_Stop();
        return true;
    }
    if (stage == PLAYING && mode == selected)
        return true;
    if (gScanStateDir != SCAN_OFF)
        CHFRSCANNER_Stop();
#ifdef ENABLE_FMRADIO_EMBEDDED
    if (gFmRadioMode)
        FM_TurnOff();
#endif
    mute();
    K10_RX_Stop();
    gMonitor = false;
    gRxIdleMode = false;
    FUNCTION_Init();
    FUNCTION_Select(FUNCTION_FOREGROUND);
    const bool reuse_patch = stage == PLAYING && selected >= K10_BC_LSB && mode >= K10_BC_LSB;
    selected = mode;
    frequency = bands[mode].start;
    bfo = 0;
    error = NULL;
    if (reuse_patch)
        return tune(frequency);
    if (!BK4819_K10IsPresent() || !si4732_init()) {
        failure("SI4732 UNAVAILABLE");
        return false;
    }
    if (mode == K10_BC_FM) {
        if (!si4732_fm_setup(reference_clock())) {
            failure("FM SETUP ERROR");
            return false;
        }
        return tune(frequency);
    }
    if (mode >= K10_BC_LSB) {
        crc = UINT32_MAX;
        position = 0;
        stage = CHECKING;
        return true;
    }
    if (!si4732_start_am(false) || !si4732_am_setup(false, reference_clock())) {
        failure("AM SETUP ERROR");
        return false;
    }
    return tune(frequency);
}

static void update_crc(const uint8_t *bytes, unsigned count)
{
    while (count--) {
        crc ^= *bytes++;
        for (unsigned i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0);
    }
}

bool K10_Broadcast_Poll(void)
{
    if (stage != CHECKING && stage != LOADING)
        return false;
    uint8_t block[128];
    unsigned bytes = stage == CHECKING ? sizeof(block) : 8u;
    if (bytes > PATCH_SIZE - position)
        bytes = PATCH_SIZE - position;
    PY25Q16_ReadBuffer(PATCH_BASE + position, block, bytes);
    update_crc(block, bytes);
    if (stage == LOADING && !si4732_patch_line(block)) {
        failure("PATCH LOAD ERROR");
        return true;
    }
    position += bytes;
    if (position != PATCH_SIZE)
        return false;
    if (~crc != PATCH_CRC) {
        failure("PATCH CRC ERROR");
    } else if (stage == CHECKING && si4732_start_am(true)) {
        position = 0;
        crc = UINT32_MAX;
        stage = LOADING;
    } else if (stage == LOADING && si4732_am_setup(true, reference_clock())) {
        tune(frequency);
    } else {
        failure("SSB SETUP ERROR");
    }
    return true;
}

bool K10_Broadcast_Tune(unsigned next)
{
    return stage == PLAYING && next >= bands[selected].min && next <= bands[selected].max && tune(next);
}

bool K10_Broadcast_SetBfo(int offset)
{
    if (stage != PLAYING || selected < K10_BC_LSB || offset < -16000 || offset > 16000)
        return false;
    if (!si4732_bfo(offset)) {
        failure("BFO ERROR");
        return false;
    }
    bfo = offset;
    return true;
}

unsigned K10_Broadcast_Mode(void) { return selected; }
unsigned K10_Broadcast_Frequency(void) { return frequency; }
int K10_Broadcast_Bfo(void) { return bfo; }

void K10_Broadcast_Limits(int32_t *minimum, int32_t *maximum)
{
    *minimum = bands[selected].min;
    *maximum = bands[selected].max;
}

const char *K10_Broadcast_Label(unsigned mode)
{
    return mode <= K10_BC_USB ? bands[mode].label : bands[0].label;
}

const char *K10_Broadcast_Status(void)
{
    static const char *const labels[] = {"OFF", "CHECKING PATCH", "LOADING PATCH", "PLAYING", "ERROR"};
    return error ? error : labels[stage];
}
