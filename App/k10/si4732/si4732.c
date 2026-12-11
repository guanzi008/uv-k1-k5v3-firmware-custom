/* SPDX-License-Identifier: MIT
 * Adapted from the UV-K10 Pro firmware project's V7 Si4732 command driver.
 * Use the F4HWN board I2C bus shared with the BK1080. */
#include "si4732.h"

#include <stddef.h>
#include "driver/i2c.h"
#include "driver/systick.h"

#define CTS UINT8_C(0x80)
#define COMMAND_ERR UINT8_C(0x40)
#define STC UINT8_C(0x01)
#define COMMAND_WAIT_MS 1000u
#define STATUS_READ_ATTEMPTS 4u

static enum si4732_error last_error = SI4732_NOT_INITIALIZED;
static uint8_t last_status;
static bool powered_up, part_confirmed, am_active, patch_mode;

static bool fail(enum si4732_error error)
{
    last_error = error;
    return false;
}

static bool write_packet(const uint8_t *data, size_t length)
{
    I2C_Start();
    const bool ok = I2C_Write(0x22) == 0 && I2C_WriteBuffer(data, length) == 0;
    I2C_Stop();
    return ok || fail(SI4732_NACK);
}

static bool read_packet(uint8_t *data, size_t length)
{
    I2C_Start();
    const bool ok = I2C_Write(0x23) == 0 && I2C_ReadBuffer(data, length) == (int)length;
    I2C_Stop();
    return ok || fail(SI4732_NACK);
}

static enum si4732_error poll_cts(void)
{
    unsigned missed = 0;
    for (uint32_t attempts = 0; attempts < COMMAND_WAIT_MS; ++attempts) {
        uint8_t status;
        if (read_packet(&status, 1u)) {
            missed = 0;
            last_status = status;
            if ((status & CTS) != 0u) {
                if ((status & COMMAND_ERR) != 0u)
                    return SI4732_COMMAND_ERROR;
                return SI4732_OK;
            }
        } else if (++missed == STATUS_READ_ATTEMPTS) {
            return SI4732_NACK;
        }
        /* Independent attempt limit also bounds a stalled SysTick. */
        SYSTICK_DelayUs(1000u);
    }
    return SI4732_TIMEOUT;
}

static bool wait_cts(void)
{
    const enum si4732_error error = poll_cts();
    return error == SI4732_OK || fail(error);
}

static bool send_command(const uint8_t *command, size_t length)
{
    return wait_cts() && write_packet(command, length) && wait_cts();
}

static bool read_response(uint8_t *response, size_t length)
{
    if (!read_packet(response, length))
        return false;
    last_status = response[0];
    if ((last_status & (CTS | COMMAND_ERR)) != CTS)
        return fail(SI4732_COMMAND_ERROR);
    return true;
}

bool si4732_get_revision(struct si4732_revision *revision)
{
    if (revision == NULL)
        return fail(SI4732_INVALID_ARGUMENT);
    if (!powered_up)
        return fail(SI4732_NOT_INITIALIZED);
    const uint8_t command = 0x10u;
    uint8_t response[9];
    if (!send_command(&command, 1u) || !read_response(response, sizeof response))
        return false;
    revision->part_number = response[1];
    revision->firmware_major = response[2];
    revision->firmware_minor = response[3];
    revision->patch_id = (uint16_t)((uint16_t)response[4] << 8) | response[5];
    revision->component_major = response[6];
    revision->component_minor = response[7];
    revision->chip_revision = response[8];
    part_confirmed = revision->part_number == 0x20u;
    if (!part_confirmed)
        return fail(SI4732_UNEXPECTED_PART);
    last_error = SI4732_OK;
    return true;
}

bool si4732_power_down(void)
{
    if (!powered_up)
        return true;
    const uint8_t down = 0x11u;
    /* 之前的命令可能留下 ERR。POWER_DOWN 允许结束失败的补丁会话。 */
    if (!write_packet(&down, 1u) || !wait_cts())
        return false;
    powered_up = am_active = patch_mode = false;
    return true;
}

bool si4732_init(void)
{
    if (am_active && !si4732_power_down())
        return false;
    if (powered_up) {
        struct si4732_revision revision;
        return si4732_get_revision(&revision);
    }
    part_confirmed = false;
    last_status = 0;
    /* Observed three-byte POWER_UP: crystal oscillator, FM, analog outputs.
     * Hardware reset/power sequencing is unresolved and intentionally absent. */
    const uint8_t power_up[] = {0x01u, 0x10u, 0x05u};
    if (!write_packet(power_up, sizeof power_up) || !wait_cts())
        return false;
    /* 按 AN332，启用 XOSCEN 后须等待至少 500 ms 让晶振稳定，随后才可首次调谐。 */
    for (uint16_t i = 0; i < 500u; ++i)
        SYSTICK_DelayUs(1000u);
    powered_up = true;
    struct si4732_revision revision;
    return si4732_get_revision(&revision);
}

static bool refresh_interrupt_status(void)
{
    /* AN332: the STC bit is updated by GET_INT_STATUS, even in polling mode. */
    const uint8_t command = 0x14u;
    return send_command(&command, 1u);
}

static bool wait_for_frequency(uint8_t status_command, uint16_t frequency)
{
    for (unsigned attempts = 0; attempts < COMMAND_WAIT_MS; ++attempts) {
        if (!refresh_interrupt_status())
            return false;
        if (last_status & STC) {
            const uint8_t tune_status[] = {status_command, 0x01u}; /* acknowledge STC */
            uint8_t response[8];
            if (!send_command(tune_status, sizeof tune_status) || !read_response(response, sizeof response))
                return false;
            const uint16_t actual = ((uint16_t)response[2] << 8) | response[3];
            if (actual != frequency)
                return fail(SI4732_TUNE_MISMATCH);
            last_error = SI4732_OK;
            return true;
        }
        SYSTICK_DelayUs(1000u);
    }
    return fail(SI4732_TIMEOUT);
}

static bool fm_tune(uint16_t frequency_10khz, bool fast)
{
    if (!part_confirmed || !powered_up || am_active)
        return fail(SI4732_NOT_INITIALIZED);
    if (frequency_10khz < 6400u || frequency_10khz > 10800u)
        return fail(SI4732_INVALID_ARGUMENT);
    const uint8_t tune[] = {
        0x20u, fast ? 1u : 0u, (uint8_t)(frequency_10khz >> 8),
        (uint8_t)frequency_10khz, 0x00u
    };
    if (!send_command(tune, sizeof tune))
        return false;
    return wait_for_frequency(0x22u, frequency_10khz);
}

bool si4732_fm_tune(uint16_t frequency_10khz) { return fm_tune(frequency_10khz, false); }
bool si4732_fm_listen_tune(uint16_t frequency_10khz) { return fm_tune(frequency_10khz, true); }

static bool set_property(uint16_t id, uint16_t value)
{
    const uint8_t request[] = {0x12, 0, id >> 8, (uint8_t)id, value >> 8, (uint8_t)value};
    return send_command(request, sizeof request);
}

static bool set_reference_clock(uint16_t reference_hz)
{
    if (!set_property(0x0201, reference_hz))
        return false;
    /* Original 8.01.49 waits 10 ms between REFCLK_FREQ and the first tune. */
    SYSTICK_DelayUs(10000u);
    return true;
}

bool si4732_fm_seek(uint16_t low, uint16_t high, uint16_t step, bool upward)
{
    /* 0x080117EC 与 0x0801A478：FM 步进、下限、上限、无回绕的搜台。 */
    const uint8_t command[] = {0x21u, upward ? 8u : 0u};
    return set_property(0x1402, step) && set_property(0x1400, low) &&
           set_property(0x1401, high) && send_command(command, sizeof command);
}

bool si4732_fm_seek_cancel(void)
{
    const uint8_t command[] = {0x22, 3}; /* CANCEL | INTACK */
    return send_command(command, sizeof command);
}

int si4732_fm_seek_poll(uint16_t *frequency)
{
    uint8_t response[8];
    if (!refresh_interrupt_status())
        return -1;
    if (!(last_status & STC))
        return 0;
    const uint8_t command[] = {0x22, 1}; /* INTACK */
    if (!send_command(command, sizeof command) || !read_response(response, sizeof response))
        return -1;
    *frequency = (uint16_t)(response[2] << 8) | response[3];
    return 1 + (response[1] & 1u);
}

bool si4732_fm_setup(uint16_t reference_hz)
{
    if (!part_confirmed || !powered_up || am_active)
        return fail(SI4732_NOT_INITIALIZED);
    /* 中文版 0x0801A398 的 FM 音量、RDS 属性与 REFCLK，按原厂顺序写入。 */
    return set_property(0x4000, 63) && set_property(0x1500, 1) &&
           set_property(0x1501, 12) && set_property(0x1502, 0xaa01) &&
           set_reference_clock(reference_hz);
}

bool si4732_start_am(bool patched)
{
    if (!part_confirmed)
        return fail(SI4732_NOT_INITIALIZED);
    if (!si4732_power_down())
        return false;
    const uint8_t up[] = {0x01, patched ? 0x31u : 0x11u, 0x05};
    if (!write_packet(up, sizeof up))
        return false;
    powered_up = am_active = true;
    patch_mode = patched;
    /* 原厂先等晶振稳定（AM 500 ms，SSB 550 ms），再查询 CTS。 */
    for (unsigned i = 0; i < (patched ? 550u : 500u); ++i)
        SYSTICK_DelayUs(1000u);
    return wait_cts();
}

enum si4732_error si4732_patch_line(const uint8_t data[8])
{
    if (!patch_mode || !data || (data[0] != 0x15 && data[0] != 0x16))
        return SI4732_INVALID_ARGUMENT;
    /* POWER_UP 和上一帧均已确认 CTS。每帧发出后确认再继续。 */
    return write_packet(data, 8u) ? poll_cts() : SI4732_NACK;
}

bool si4732_am_filter(void)
{
    return am_active && set_property(0x3302, 0) && set_property(0x3103, 0x7800);
}

bool si4732_am_setup(bool ssb, uint16_t reference_hz)
{
    if (!am_active || ssb != patch_mode)
        return fail(SI4732_NOT_INITIALIZED);
    /* 原厂 0x0801A782 得到 0x9012，另从音量、软静音和 AVC 属性恢复音频。 */
    if (ssb && !set_property(0x0101, 0x9012))
        return false;
    const uint8_t agc[] = {0x48, 1, 0};
    return set_property(0x4000, 63) &&
           (ssb || (send_command(agc, sizeof agc) && si4732_am_filter())) &&
           set_reference_clock(reference_hz);
}

bool si4732_am_tune(enum si4732_demod mode, uint16_t khz)
{
    if (!am_active || (mode != SI4732_AM) != patch_mode)
        return fail(SI4732_NOT_INITIALIZED);
    if (mode < SI4732_AM || mode > SI4732_USB || khz < 150u || khz > 30000u)
        return fail(SI4732_INVALID_ARGUMENT);
    /* 原厂 0x0801A548 的低/高边带位和 1800 kHz 分界；AM 使用自动调谐电容。
     * 标准 AM 命令发送完整的两个 ANTCAP 字节，再核对 STC 和实际频率。 */
    uint8_t band = mode == SI4732_AM ? 1u : mode == SI4732_LSB ? 0x40u : 0x80u;
    const uint8_t tune[] = {0x40, band, khz >> 8, (uint8_t)khz, 0,
                            (patch_mode && khz >= 1800u) ? 1u : 0u};
    return send_command(tune, sizeof tune) && wait_for_frequency(0x42u, khz);
}

bool si4732_bfo(int16_t hz)
{
    return patch_mode && set_property(0x0100u, (uint16_t)hz);
}

bool si4732_fm_rssi(uint8_t *dbuv)
{
    if (!part_confirmed || !powered_up || am_active || !dbuv)
        return fail(SI4732_NOT_INITIALIZED);
    /* 按 AN332 读取 FM_RSQ_STATUS，INTACK=0 保留中断状态，RESP4 给出 RSSI。 */
    const uint8_t command[] = {0x23u, 0x00u};
    uint8_t response[8];
    if (!send_command(command, sizeof command) || !read_response(response, sizeof response))
        return false;
    *dbuv = response[4];
    last_error = SI4732_OK;
    return true;
}

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
bool si4732_app_io(const uint8_t *cmd, uint8_t count, uint8_t *reply, uint8_t reply_count, uint16_t timeout)
{
    if (!cmd || !count || count > 8 || (reply_count && !reply) || reply_count > 16 || !timeout)
        return false;
    if (cmd[0] == 0x11)
        return count == 1 && !reply_count && si4732_power_down();
    if (cmd[0] == 0x01) {
        if (count != 3 || cmd[2] != 0x05 || reply_count)
            return false;
        if (cmd[1] == 0x10)
            return si4732_init();
        if (cmd[1] != 0x11 && cmd[1] != 0x31)
            return false;
        return (part_confirmed || si4732_init()) && si4732_start_am(cmd[1] == 0x31);
    }
    return powered_up && send_command(cmd, count) && (!reply_count || read_response(reply, reply_count));
}
#endif

enum si4732_error si4732_last_error(void)
{
    return last_error;
}

uint8_t si4732_last_status(void)
{
    return last_status;
}
