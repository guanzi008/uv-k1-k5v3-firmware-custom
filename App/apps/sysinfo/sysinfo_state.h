/* SPDX-License-Identifier: Apache-2.0 */
/* TonTo SystemInfo ABI, iittu/TonTo-uvk10pro 289705d. */
#pragma once
#include "../app_api.h"

struct system_core {
    uint32_t flash_used;
    uint32_t flash_total;
    uint32_t ram_used;
    uint32_t ram_total;
    uint32_t ram_free_now;
    uint32_t ram_free_min;
    uint32_t stack_used_max;
    uint32_t uid[3];
    uint32_t cpuid;
    uint32_t silicon_rev;
    const char *edition;
    const char *version;
    const char *build_date;
    const char *build_time;
    const char *build_commit;
    uint16_t battery_voltage;
    uint16_t vdd_mv;
    int16_t temperature;
    bool temperature_valid;
    bool vdd_valid;
    uint8_t battery_percent;
    uint8_t battery_type;
    uint8_t cpu_mhz;
    uint8_t reset_source;
    uint8_t clock_source;
    uint8_t rdp_state;
    uint8_t bor_state;
    uint8_t boot_mode;
    uint8_t option_modes;
    uint8_t flash_wait_states;
};

struct sysinfo_state {
    const app_api_t *api;
    struct system_core core;
    uint16_t channels_used;
    uint16_t channels_hf;
    uint16_t channels_vhf;
    uint16_t channels_uhf;
    uint16_t channels_air;
    uint16_t channels_other;
    uint16_t channels_am;
    uint16_t channels_fm;
    uint16_t channels_wide;
    uint16_t channels_narrow;
    uint16_t channels_ctcss;
    uint16_t channels_dcs;
    uint8_t lists_used;
    uint16_t scroll;
    uint16_t target;
    uint16_t row_count;
    bool running;
    bool dirty;
    bool suspended;
};
