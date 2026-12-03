/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_broadcast.h"

#include <stddef.h>

#include "app/chFrScanner.h"
#include "audio.h"
#include "driver/py25q16.h"
#include "functions.h"
#include "k10/si4732/si4732.h"
#include "k10_config_layout.h"
#include "k10_cps.h"
#include "k10_memory.h"
#include "k10_rx.h"
#include "misc.h"
#ifdef ENABLE_FMRADIO
#include "driver/bk1080.h"
#endif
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
    {"关",     0,     0,     0, SI4732_AM},
    {"FM",   6400, 10800,  8750, SI4732_AM},
    {"LW AM", 150,   519,   198, SI4732_AM},
    {"MW AM", 520,  1799,   999, SI4732_AM},
    {"SW AM",1800, 30000,  6000, SI4732_AM},
    {"LSB",   520, 30000,  7100, SI4732_LSB},
    {"USB",   520, 30000, 14200, SI4732_USB},
#ifdef ENABLE_FMRADIO
    {"FM BK", 7600, 10800, 8750, SI4732_AM},
#endif
};
static unsigned selected, frequency, stage, position, preset;
static int bfo;
static uint32_t crc;
static const char *error;

unsigned K10_Broadcast_FmFrequency(unsigned slot)
{
    uint32_t value;
    PY25Q16_ReadBuffer(0x12108u + 8u * slot, &value, sizeof(value));
    return K10_CONFIG_BroadcastFrequency(0, value) ? value / 1000u : 0;
}

unsigned K10_Broadcast_FmBookmark(void)
{
    uint8_t selection[2];
    PY25Q16_ReadBuffer(0x12100u, selection, sizeof(selection));
    if (selection[0] == 1 && selection[1] < FM_CHANNELS_MAX) {
        unsigned slot = selection[1];
        for (unsigned remaining = FM_CHANNELS_MAX; remaining; --remaining) {
            if (K10_Broadcast_FmFrequency(slot + 1u))
                return slot + 1u;
            slot = (slot + 1u) % FM_CHANNELS_MAX;
        }
    }
    return 0;
}

unsigned K10_Broadcast_LastMode(void)
{
    return ARRAY_SIZE(bands) - 1u;
}

static bool sideband(unsigned mode)
{
    return mode == K10_BC_LSB || mode == K10_BC_USB;
}

static void power_down(void)
{
#ifdef ENABLE_FMRADIO
    if (selected == K10_BC_BK1080) {
        BK1080_Init0();
        return;
    }
#endif
    si4732_power_down();
}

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
    power_down();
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
        power_down();
    }
    selected = stage = preset = 0;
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
    bool ok;
#ifdef ENABLE_FMRADIO
    if (selected == K10_BC_BK1080) {
        next -= next % 10u;
        if (BK1080_K10Active())
            BK1080_SetFrequency(next / 10u, 1);
        else
            BK1080_Init(next / 10u, 1);
        ok = BK1080_K10Active();
    } else
#endif
    {
        ok = selected == K10_BC_FM ? si4732_fm_listen_tune(next)
                                   : si4732_am_tune(bands[selected].demodulator, next);
    }
    if (!ok || (sideband(selected) && (!si4732_am_filter() || !si4732_bfo(bfo)))) {
        failure("调谐失败");
        return false;
    }
    frequency = next;
    stage = PLAYING;
    error = NULL;
    AUDIO_AudioPathOn();
    gEnableSpeaker = true;
    return true;
}

bool K10_Broadcast_SetMode(unsigned mode)
{
    if (mode > K10_Broadcast_LastMode())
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
    const bool reuse_patch = stage == PLAYING && sideband(selected) && sideband(mode);
    if (!reuse_patch && K10_Broadcast_Active() && (selected == K10_BC_BK1080 || mode == K10_BC_BK1080))
        power_down();
    selected = mode;
    preset = 0;
    frequency = bands[mode].start;
    if (mode == K10_BC_FM || mode == K10_BC_BK1080) {
        preset = K10_Broadcast_FmBookmark();
        const unsigned saved = K10_Broadcast_FmFrequency(preset);
        if (saved)
            frequency = saved;
    }
    bfo = 0;
    error = NULL;
    if (reuse_patch)
        return tune(frequency);
#ifdef ENABLE_FMRADIO
    if (mode == K10_BC_BK1080) {
        if (!BK4819_K10IsPresent()) {
            failure("BK4829 UNAVAILABLE");
            return false;
        }
        return tune(frequency);
    }
#endif
    if (!BK4819_K10IsPresent() || !si4732_init()) {
        failure("SI4732 UNAVAILABLE");
        return false;
    }
    if (mode == K10_BC_FM) {
        if (!si4732_fm_setup(reference_clock())) {
            failure("调频配置失败");
            return false;
        }
        return tune(frequency);
    }
    if (sideband(mode)) {
        crc = UINT32_MAX;
        position = 0;
        stage = CHECKING;
        return true;
    }
    if (!si4732_start_am(false) || !si4732_am_setup(false, reference_clock())) {
        failure("调幅配置失败");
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
        failure("补丁加载失败");
        return true;
    }
    position += bytes;
    if (position != PATCH_SIZE)
        return false;
    if (~crc != PATCH_CRC) {
        failure("补丁校验失败");
    } else if (stage == CHECKING && si4732_start_am(true)) {
        position = 0;
        crc = UINT32_MAX;
        stage = LOADING;
    } else if (stage == LOADING && si4732_am_setup(true, reference_clock())) {
        tune(frequency);
    } else {
        failure("边带配置失败");
    }
    return true;
}

bool K10_Broadcast_Tune(unsigned next)
{
    if (stage != PLAYING || next < bands[selected].min || next > bands[selected].max || !tune(next))
        return false;
    preset = 0;
    return true;
}

bool K10_Broadcast_SetBfo(int offset)
{
    if (stage != PLAYING || !sideband(selected) || offset < -16000 || offset > 16000)
        return false;
    if (!si4732_bfo(offset)) {
        failure("边带调谐失败");
        return false;
    }
    bfo = offset;
    return true;
}

struct broadcast_record {
    uint32_t frequency;
    uint8_t demodulator, reserved;
    int16_t bfo;
};
_Static_assert(sizeof(struct broadcast_record) == 8, "stock broadcast record");

static unsigned group(void)
{
    if (selected == K10_BC_BK1080)
        return 0;
    return selected >= K10_BC_SW ? 3 : selected - 1u;
}

static uint32_t record_address(unsigned index)
{
    return 0x12108u + 512u * group() + index * sizeof(struct broadcast_record);
}

unsigned K10_Broadcast_Presets(void)
{
    return !selected ? 0 : group() == 3 ? 128 : 32;
}

unsigned K10_Broadcast_Preset(void) { return preset; }

bool K10_Broadcast_Recall(unsigned index)
{
    if (stage != PLAYING || index > K10_Broadcast_Presets())
        return false;
    struct broadcast_record record;
    PY25Q16_ReadBuffer(record_address(index), &record, sizeof(record));
    const unsigned band = group();
    if (!K10_CONFIG_BroadcastFrequency(band, record.frequency)) {
        error = "预置为空";
        return false;
    }
    unsigned mode = selected;
    if (band == 3) {
        mode = record.demodulator == SI4732_LSB ? K10_BC_LSB :
               record.demodulator == SI4732_USB ? K10_BC_USB : K10_BC_SW;
    }
    const unsigned next = record.frequency / (band == 0 ? 1000u : 100u);
    if (!K10_Broadcast_SetMode(mode))
        return false;
    bfo = sideband(mode) && record.bfo >= -16000 && record.bfo <= 16000 ? record.bfo : 0;
    if (stage == PLAYING && !tune(next))
        return false;
    if (stage != PLAYING)
        frequency = next;
    preset = index;
    error = NULL;
    return true;
}

bool K10_Broadcast_Save(unsigned index)
{
    if (stage != PLAYING || index > K10_Broadcast_Presets() || !K10_CPS_AccessAllowed())
        return false;
    const uint32_t address = record_address(index);
    struct broadcast_record record;
    if (!K10_MEMORY_Recover())
        return false;
    PY25Q16_ReadBuffer(address, &record, sizeof(record));
    const unsigned band = group();
    const struct broadcast_record saved = {
        .frequency = frequency * (band == 0 ? 1000u : 100u),
        .demodulator = band ? bands[selected].demodulator : 0,
        .reserved = record.reserved,
        .bfo = bfo,
    };
    if (!K10_CONFIG_BroadcastFrequency(band, saved.frequency) ||
        ((saved.frequency != record.frequency || saved.demodulator != record.demodulator || saved.bfo != record.bfo) &&
         !K10_MEMORY_WriteConfig(address, (const uint8_t *)&saved, sizeof(saved)))) {
        error = "预置保存失败";
        return false;
    }
    preset = index;
    error = NULL;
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
    return mode <= K10_Broadcast_LastMode() ? bands[mode].label : bands[0].label;
}

const char *K10_Broadcast_Status(void)
{
    static const char *const labels[] = {"关", "检查补丁", "加载补丁", "播放中", "失败"};
    return error ? error : labels[stage];
}
