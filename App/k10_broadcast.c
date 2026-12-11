/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_broadcast.h"

#include <stddef.h>
#include <string.h>

#include "app/chFrScanner.h"
#include "audio.h"
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
#include "board.h"
#endif
#include "driver/bk4819.h"
#include "driver/py25q16.h"
#include "functions.h"
#include "k10/si4732/si4732.h"
#include "k10_config_layout.h"
#include "k10_cps.h"
#include "k10_memory.h"
#include "k10_rx.h"
#include "misc.h"
#include "settings.h"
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
static unsigned selected, frequency, stage, position, preset, storage_group;
static uint8_t radio_steps[2];
static bool selection_changed, patch_restarted;
/* 译码期间可以临时改变解调和 BFO，原来的收音台位仍是持久化来源。 */
static uint8_t playback_mode;
static int16_t playback_bfo;
static int bfo;
static uint32_t crc;
static const char *error;

struct broadcast_record {
    uint32_t frequency;
    uint8_t demodulator, reserved;
    int16_t bfo;
};
struct broadcast_header {
    uint8_t memory, index, reserved[2], am_step, ssb_step, options[2];
    struct broadcast_record vfo;
};
_Static_assert(sizeof(struct broadcast_record) == 8, "stock broadcast record");
_Static_assert(sizeof(struct broadcast_header) == 16, "stock broadcast header");

static uint32_t group_address(unsigned group)
{
    return 0x12100u + 512u * group;
}

static unsigned mode_group(unsigned mode)
{
    if (mode == K10_BC_BK1080)
        return 0;
    return mode >= K10_BC_SW ? 3 : mode - 1u;
}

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

static bool power_down(void)
{
#ifdef ENABLE_FMRADIO
    if (selected == K10_BC_BK1080)
        return BK1080_K10PowerDown();
#endif
    return si4732_power_down();
}

#ifndef ENABLE_FEAT_F4HWN_OVERLAY_APPS
static
#endif
uint16_t K10_Broadcast_ReferenceClock(void)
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
    (void)power_down();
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
    (void)K10_Broadcast_Pause();
    selected = stage = preset = playback_mode = 0;
    error = NULL;
}

void K10_Broadcast_Stop(void)
{
    const bool restore = K10_Broadcast_Active();
    K10_Broadcast_Shutdown();
    if (restore)
        RADIO_SetupRegisters(true);
}

static const char *si4732_tune_error(void)
{
    switch (si4732_last_error()) {
    case SI4732_NACK: return "调谐无应答";
    case SI4732_TIMEOUT: return "调谐超时";
    case SI4732_COMMAND_ERROR: return "芯片拒绝调谐";
    case SI4732_TUNE_MISMATCH: return "频率回读不符";
    default: return "调谐失败";
    }
}

static bool tune(unsigned next)
{
    mute();
    const char *reason = NULL;
#ifdef ENABLE_FMRADIO
    if (selected == K10_BC_BK1080) {
        next -= next % 10u;
        if (BK1080_K10Active())
            BK1080_SetFrequency(next / 10u, 1);
        else
            BK1080_Init(next / 10u, 1);
        if (!BK1080_K10Active())
            reason = "调谐失败";
    } else
#endif
    {
        const bool tuned = selected == K10_BC_FM ? si4732_fm_listen_tune(next)
                                                : si4732_am_tune(bands[selected].demodulator, next);
        if (!tuned)
            reason = si4732_tune_error();
        else if (sideband(selected) && (!si4732_am_filter() || !si4732_bfo(bfo)))
            reason = "边带设置失败";
    }
    if (reason) {
        failure(reason);
        return false;
    }
    frequency = next;
    stage = PLAYING;
    error = NULL;
    AUDIO_AudioPathOn();
    gEnableSpeaker = true;
    return true;
}

static bool start_tuner(void)
{
    mute();
    error = NULL;
#ifdef ENABLE_FMRADIO
    if (selected == K10_BC_BK1080) {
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
    if (selected == K10_BC_FM) {
        if (!si4732_fm_setup(K10_Broadcast_ReferenceClock())) {
            failure("调频配置失败");
            return false;
        }
        return tune(frequency);
    }
    if (sideband(selected)) {
        crc = UINT32_MAX;
        position = 0;
        patch_restarted = false;
        stage = CHECKING;
        return true;
    }
    if (!si4732_start_am(false) || !si4732_am_setup(false, K10_Broadcast_ReferenceClock())) {
        failure("调幅配置失败");
        return false;
    }
    return tune(frequency);
}

static void restore_playback(void)
{
    selected = playback_mode;
    bfo = playback_bfo;
    playback_mode = 0;
}

bool K10_Broadcast_DecodeStart(bool ft8, unsigned pitch)
{
    if (stage != PLAYING || selected == K10_BC_BK1080 || playback_mode)
        return false;
    playback_mode = selected;
    playback_bfo = bfo;
    /* Si4732 的模拟输出和扬声器通路继续运行。BK4829 只留来话检测。 */
    BK4819_SetAF(BK4819_AF_MUTE);
    if (selected == K10_BC_FM || selected == K10_BC_USB || (!ft8 && selected == K10_BC_LSB))
        return true;

    const bool reuse = sideband(selected);
    selected = K10_BC_USB;
    /* USB 中把参考载波移到标称频率下方，使 CW 载波产生目标音调。 */
    if (!reuse)
        bfo = ft8 ? 0 : -(int)pitch;
    if (reuse ? tune(frequency) : start_tuner())
        return true;
    K10_Broadcast_DecodeStop();
    return false;
}

bool K10_Broadcast_DecodeActive(void)
{
    return playback_mode && K10_Broadcast_Active();
}

bool K10_Broadcast_DecodeReady(void)
{
    return playback_mode && stage == PLAYING;
}

void K10_Broadcast_DecodeStop(void)
{
    if (!playback_mode)
        return;
    const bool same = stage == PLAYING && selected == playback_mode && bfo == playback_bfo;
    const bool reuse = stage == PLAYING && sideband(selected) && sideband(playback_mode);
    const char *decode_error = stage == FAILED ? error : NULL;
    restore_playback();
    if (same)
        return;
    if (reuse)
        (void)tune(frequency);
    else if (start_tuner() && stage == PLAYING && decode_error)
        error = decode_error;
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
    if (!reuse_patch && K10_Broadcast_Active() && (selected == K10_BC_BK1080 || mode == K10_BC_BK1080) &&
        !K10_Broadcast_Pause())
        return false;
    selected = mode;
    storage_group = mode_group(mode);
    preset = 0;
    frequency = bands[mode].start;
    if (!storage_group) {
        preset = K10_Broadcast_FmBookmark();
        const unsigned saved = K10_Broadcast_FmFrequency(preset);
        if (saved)
            frequency = saved;
    }
    bfo = 0;
    return reuse_patch ? tune(frequency) : start_tuner();
}

bool K10_Broadcast_Pause(void)
{
    if (!selected || stage == STOPPED)
        return true;
    mute();
    if (!power_down())
        return false;
    stage = STOPPED;
    if (playback_mode)
        restore_playback();
    return true;
}

bool K10_Broadcast_Resume(void)
{
    return selected && (stage == PLAYING ? tune(frequency) : start_tuner());
}

static void update_crc(const uint8_t *bytes, unsigned count)
{
    while (count--) {
        crc ^= *bytes++;
        for (unsigned i = 0; i < 8; ++i)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0);
    }
}

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
bool K10_Broadcast_AppPatch(void)
{
    uint8_t block[128];
    const uint32_t saved_crc = crc;
    crc = UINT32_MAX;
    for (unsigned pass = 0; pass < 2; ++pass) {
        crc = UINT32_MAX;
        for (unsigned position = 0; position < PATCH_SIZE; position += sizeof(block)) {
            BOARD_PowerSenseService();
            const unsigned bytes = MIN(sizeof(block), PATCH_SIZE - position);
            PY25Q16_ReadBuffer(PATCH_BASE + position, block, bytes);
            update_crc(block, bytes);
            if (pass)
                for (unsigned offset = 0; offset < bytes; offset += 8u)
                    if (si4732_patch_line(block + offset) != SI4732_OK) {
                        crc = saved_crc;
                        return false;
                    }
        }
        if (~crc != PATCH_CRC) {
            crc = saved_crc;
            return false;
        }
    }
    crc = saved_crc;
    return true;
}
#endif

bool K10_Broadcast_Poll(void)
{
    if (stage != CHECKING && stage != LOADING)
        return false;
    uint8_t block[128];
    unsigned bytes = sizeof(block);
    if (bytes > PATCH_SIZE - position)
        bytes = PATCH_SIZE - position;
    /* Both passes read the same NOR blocks through the DMA path. */
    PY25Q16_ReadBuffer(PATCH_BASE + position, block, bytes);
    update_crc(block, bytes);
    if (stage == LOADING) {
        for (unsigned offset = 0; offset < bytes; offset += 8u) {
            const enum si4732_error reason = si4732_patch_line(block + offset);
            if (reason == SI4732_OK)
                continue;
            /* A partially accepted command cannot safely be sent twice. */
            if (!patch_restarted && (reason == SI4732_NACK || reason == SI4732_TIMEOUT)) {
                patch_restarted = true;
                if (si4732_start_am(true)) {
                    position = 0;
                    crc = UINT32_MAX;
                    return true;
                }
            }
            failure(reason == SI4732_COMMAND_ERROR ? "芯片拒绝补丁" :
                    reason == SI4732_NACK ? "补丁无应答" :
                    reason == SI4732_TIMEOUT ? "补丁超时" : "补丁数据错误");
            return true;
        }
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
    } else if (stage == LOADING && si4732_am_setup(true, K10_Broadcast_ReferenceClock())) {
        tune(frequency);
    } else {
        failure("边带配置失败");
    }
    return true;
}

bool K10_Broadcast_Tune(unsigned next)
{
#ifdef ENABLE_FMRADIO_EMBEDDED
    const unsigned range = gFmRadioMode && storage_group ? storage_group + 1u : selected;
#else
    const unsigned range = selected;
#endif
    if (stage != PLAYING || next < bands[range].min || next > bands[range].max || !tune(next))
        return false;
    preset = 0;
    selection_changed = true;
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

static uint32_t record_address(unsigned index)
{
    return group_address(storage_group) + 8u + index * sizeof(struct broadcast_record);
}

unsigned K10_Broadcast_Presets(void)
{
    return !selected ? 0 : storage_group == 3 ? 128 : 32;
}

unsigned K10_Broadcast_Preset(void) { return preset; }

static bool radio_station(const struct broadcast_record *record, unsigned index)
{
    const unsigned mode = record->demodulator == SI4732_LSB ? K10_BC_LSB :
                          record->demodulator == SI4732_USB ? K10_BC_USB : storage_group + 1u;
    const bool reuse = stage == PLAYING && sideband(selected) == sideband(mode);
    selected = mode;
    bfo = sideband(mode) && record->bfo >= -16000 && record->bfo <= 16000 ? record->bfo / 10 * 10 : 0;
    uint32_t word = record->frequency;
    if (!index) {
        const uint32_t step = 100u * radio_steps[sideband(mode)];
        word -= (word - 100u * bands[storage_group + 1u].min) % step;
    }
    frequency = word / 100u;
    preset = index;
    return reuse ? tune(frequency) : start_tuner();
}

static bool radio_recall(unsigned first, int direction)
{
    const unsigned count = storage_group == 3 ? 128u : 32u;
    unsigned index = (first - 1u) & (count - 1u);
    for (unsigned i = 0; i < count; ++i) {
        struct broadcast_record record;
        PY25Q16_ReadBuffer(record_address(index + 1u), &record, sizeof record);
        if (K10_CONFIG_BroadcastFrequency(storage_group, record.frequency))
            return radio_station(&record, index + 1u);
        index = (index + direction) & (count - 1u);
    }
    error = "预置为空";
    return false;
}

static bool open_radio_group(unsigned group, bool start_am)
{
    if (!group || group > 3 || !K10_Broadcast_Pause())
        return false;
    storage_group = group;
    struct broadcast_header header;
    PY25Q16_ReadBuffer(group_address(group), &header, sizeof header);
    static const uint8_t steps[] = {1, 5, 10};
    radio_steps[0] = header.am_step < 3 ? steps[header.am_step] : 1;
    radio_steps[1] = header.ssb_step < 3 ? steps[header.ssb_step] : 1;
    selection_changed = false;
    if (!start_am && header.memory == 1 && radio_recall(header.index + 1u, 1))
        return true;
    if (stage == FAILED)
        return false;
    struct broadcast_record record = header.vfo;
    if (!K10_CONFIG_BroadcastFrequency(group, record.frequency))
        record = (struct broadcast_record){.frequency = bands[group + 1u].start * 100u};
    if (start_am)
        record.demodulator = SI4732_AM;
    return radio_station(&record, 0);
}

bool K10_Broadcast_OpenGroup(unsigned group) { return open_radio_group(group, false); }

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
bool K10_Broadcast_OpenAmGroup(unsigned group) { return open_radio_group(group, true); }

bool K10_Broadcast_NextSideband(void)
{
    if (stage != PLAYING || !storage_group || selected == K10_BC_USB)
        return false;
    const bool reuse = selected == K10_BC_LSB;
    selected = reuse ? K10_BC_USB : K10_BC_LSB;
    if (!reuse)
        bfo = 0;
    preset = 0;
    selection_changed = true;
    return reuse ? tune(frequency) : start_tuner();
}
#endif

bool K10_Broadcast_ToggleMemory(void)
{
    if (stage != PLAYING || !K10_Broadcast_SaveSelection())
        return false;
    if (!preset) {
        uint8_t saved;
        PY25Q16_ReadBuffer(group_address(storage_group) + 1u, &saved, 1);
        const bool recalled = radio_recall(saved + 1u, 1);
        selection_changed = recalled;
        return recalled;
    }
    struct broadcast_record vfo;
    PY25Q16_ReadBuffer(record_address(0), &vfo, sizeof vfo);
    if (!K10_CONFIG_BroadcastFrequency(storage_group, vfo.frequency))
        vfo = (struct broadcast_record){.frequency = bands[storage_group + 1u].start * 100u};
    const bool recalled = radio_station(&vfo, 0);
    selection_changed = recalled;
    return recalled;
}

void K10_Broadcast_Step(int direction)
{
    if (stage != PLAYING)
        return;
    if (preset) {
        if (radio_recall(preset + direction, direction))
            selection_changed = true;
    } else {
        const struct band *range = &bands[storage_group + 1u];
        int next = (int)frequency + direction * radio_steps[sideband(selected)];
        if (next >= range->min && next <= range->max && tune((unsigned)next))
            selection_changed = true;
    }
}

bool K10_Broadcast_SaveSelection(void)
{
    if (!selected || stage == FAILED || !selection_changed)
        return true;
    const uint32_t address = group_address(storage_group);
    struct broadcast_header old;
    PY25Q16_ReadBuffer(address, &old, sizeof old);
    struct broadcast_header updated = old;
    updated.memory = preset != 0;
    if (preset)
        updated.index = preset - 1u;
    else {
        updated.vfo.frequency = frequency * 100u;
        updated.vfo.demodulator = bands[playback_mode ? playback_mode : selected].demodulator;
        updated.vfo.bfo = playback_mode ? playback_bfo : bfo;
    }
    if (!memcmp(&old, &updated, sizeof old) ||
        K10_MEMORY_WriteConfig(address, (const uint8_t *)&updated, sizeof updated)) {
        selection_changed = false;
        return true;
    }
    error = "预置保存失败";
    return false;
}

#ifdef ENABLE_FMRADIO_EMBEDDED
bool K10_Broadcast_SaveFM(void)
{
    struct {
        struct broadcast_header header;
        struct broadcast_record slots[FM_CHANNELS_MAX];
    } bank;
    PY25Q16_ReadBuffer(group_address(0), &bank, sizeof bank);
    const uint8_t memory = gEeprom.FM_IsMrMode;
    const uint8_t index = gEeprom.FM_SelectedChannel;
    const uint32_t vfo = 10000u * gEeprom.FM_SelectedFrequency;
    bool changed = bank.header.memory != memory || (memory && bank.header.index != index);
    bank.header.memory = memory;
    if (memory)
        bank.header.index = index;
    if (bank.header.vfo.frequency / 10000u != vfo / 10000u && K10_CONFIG_BroadcastFrequency(0, vfo)) {
        bank.header.vfo.frequency = vfo;
        changed = true;
    }
    for (unsigned i = 0; i < FM_CHANNELS_MAX; ++i) {
        const uint32_t old = bank.slots[i].frequency;
        const bool valid = K10_CONFIG_BroadcastFrequency(0, old);
        const uint16_t frequency = valid ? old / 10000u : UINT16_MAX;
        if (frequency == gFM_Channels[i])
            continue;
        bank.slots[i].frequency = gFM_Channels[i] == UINT16_MAX ? UINT32_MAX : 10000u * gFM_Channels[i];
        changed = true;
    }
    return !changed || K10_MEMORY_WriteConfig(group_address(0), (const uint8_t *)&bank, sizeof bank);
}
#endif

bool K10_Broadcast_Recall(unsigned index)
{
    if (stage != PLAYING || index > K10_Broadcast_Presets())
        return false;
    struct broadcast_record record;
    PY25Q16_ReadBuffer(record_address(index), &record, sizeof(record));
    const unsigned band = storage_group;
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
    const unsigned band = storage_group;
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
