/* SPDX-License-Identifier: Apache-2.0 */
/* SystemInfo collection adapted from iittu/TonTo-uvk10pro 289705d.
 * Channel statistics read K10 stock records through the resident service. */
#define APP_K10 1
/* Shared by standalone SystemInfo and the bilingual resident service. */
#include "sysinfo_state.h"
#define UID_ADDRESS       0x1FFF3000u
#define CPUID_ADDRESS     0xE000ED00u
#define ADC1_ADDRESS      0x40012400u
#define DBGMCU_ID_ADDRESS 0x40015800u
#define RCC_CFGR_ADDRESS  0x40021008u
#define RCC_CSR_ADDRESS   0x40021060u
#define SYSCFG_CFGR1_ADDRESS 0x40010000u
#define FLASH_ACR_ADDRESS 0x40022000u
#define FLASH_OPTR_ADDRESS 0x40022020u
#define FLASH_BORCR_ADDRESS 0x40022024u
#define SYSINFO_ADC_SR_EOC        (1u << 1)
#define SYSINFO_ADC_CR2_EXTTRIG   (1u << 20)
#define SYSINFO_ADC_CR2_SWSTART   (1u << 22)
#define SYSINFO_ADC_CR2_TSVREFE   (1u << 23)
#define SYSINFO_ADC_CHANNEL_MASK  0x1Fu
#define SYSINFO_ADC_CHANNEL_TEMP  16u
#define SYSINFO_ADC_CHANNEL_VREF  17u
#define SYSINFO_ADC_SAMPLE_16_17_MASK (0x3Fu << 18)
#define SYSINFO_ADC_SAMPLE_16_17_LONG (0x3Fu << 18)
#define RESET_OPTION_FLAG (1u << 25)
#define RESET_PIN_FLAG    (1u << 26)
#define RESET_POWER_FLAG  (1u << 27)
#define RESET_SOFT_FLAG   (1u << 28)
#define RESET_IWDG_FLAG   (1u << 29)
#define RESET_WWDG_FLAG   (1u << 30)

static void refresh_power(struct sysinfo_state *state)
{
    state->api->battery_sample();
    state->core.battery_voltage = *state->api->sys_battery_voltage;
    state->core.battery_percent = (uint8_t)state->api->sys_battery_percent(state->core.battery_voltage);
    state->core.battery_type = *(const uint8_t *)state->api->sys_battery_type;
}

static void refresh_memory(struct sysinfo_state *state)
{
    const uint32_t capacity = state->core.ram_total - state->core.ram_used;
    uint32_t free_now = state->api->sys_stack_free_now();
    uint32_t free_min = state->api->sys_stack_free_min();

    if (free_now > capacity)
        free_now = capacity;
    if (free_min > capacity)
        free_min = capacity;
    state->core.ram_free_now = free_now;
    state->core.ram_free_min = free_min;
    state->core.stack_used_max = capacity - free_min;
}

static bool adc_read_channel(volatile uint32_t *adc, uint8_t channel,
                             uint16_t *sample)
{
    adc[14] = (adc[14] & ~SYSINFO_ADC_CHANNEL_MASK) | channel;
    adc[0] = ~SYSINFO_ADC_SR_EOC;
    adc[2] |= SYSINFO_ADC_CR2_SWSTART | SYSINFO_ADC_CR2_EXTTRIG;

    uint16_t timeout = 0xFFFFu;
    while ((adc[0] & SYSINFO_ADC_SR_EOC) == 0u && --timeout != 0u)
        ;
    if (timeout == 0u)
        return false;

    *sample = (uint16_t)(adc[20] & 0x0FFFu);
    return true;
}

static void refresh_temperature(struct sysinfo_state *state)
{
    volatile uint32_t *const adc = (volatile uint32_t *)ADC1_ADDRESS;
    const uint32_t saved_cr2 = adc[2];
    const uint32_t saved_smpr2 = adc[4];
    const uint32_t saved_sqr3 = adc[14];
    uint16_t temp_sample = 0u;
    uint16_t vref_sample = 0u;

    adc[2] = saved_cr2 | SYSINFO_ADC_CR2_TSVREFE;
    adc[4] = (saved_smpr2 & ~SYSINFO_ADC_SAMPLE_16_17_MASK) |
             SYSINFO_ADC_SAMPLE_16_17_LONG;
    state->api->delay_ms(1u);

    const bool temp_ok = adc_read_channel(adc, SYSINFO_ADC_CHANNEL_TEMP, &temp_sample);
    const bool vref_ok = adc_read_channel(adc, SYSINFO_ADC_CHANNEL_VREF, &vref_sample);

    adc[14] = saved_sqr3;
    adc[4] = saved_smpr2;
    adc[2] = saved_cr2;

    if (!vref_ok || vref_sample == 0u) {
        state->core.vdd_valid = false;
        state->core.temperature_valid = false;
        return;
    }

    state->core.vdd_mv = (uint16_t)state->api->uidivmod(4095u * 1200u, vref_sample);
    state->core.vdd_valid = true;
    if (!temp_ok) {
        state->core.temperature_valid = false;
        return;
    }

    const uint32_t sensor_mv =
        (uint32_t)state->api->uidivmod((uint32_t)temp_sample * 1200u, vref_sample);
    if (sensor_mv >= 760u)
        state->core.temperature = (int16_t)(30u +
            (uint32_t)state->api->uidivmod((sensor_mv - 760u) * 10u, 25u));
    else
        state->core.temperature = (int16_t)(30 - (int32_t)
            (uint32_t)state->api->uidivmod((760u - sensor_mv) * 10u, 25u));
    state->core.temperature_valid = true;
}

static void load_system_info(struct sysinfo_state *state)
{
    uint32_t list_mask = 0u;
    const uint32_t reset_flags =
        *(const volatile uint32_t *)RCC_CSR_ADDRESS;

#if defined(APP_K10) || defined(ENABLE_K10)
    const uint32_t app_base = 0x08002000u;
#else
    const uint32_t app_base = 0x08002800u;
#endif
    state->core.flash_used = (uint32_t)(uintptr_t)state->api->sys_flash_end - app_base;
    state->core.flash_total = 0x08020000u - app_base;
    state->core.ram_used = (uint32_t)(uintptr_t)state->api->sys_ram_end - 0x20000000u;
    state->core.ram_total = 16u * 1024u;
    refresh_memory(state);
    state->core.uid[0] = *(const uint32_t *)(UID_ADDRESS + 0u);
    state->core.uid[1] = *(const uint32_t *)(UID_ADDRESS + 4u);
    state->core.uid[2] = *(const uint32_t *)(UID_ADDRESS + 8u);
    state->core.cpuid = *(const volatile uint32_t *)CPUID_ADDRESS;
    state->core.silicon_rev = *(const volatile uint32_t *)DBGMCU_ID_ADDRESS;
    state->core.clock_source = (uint8_t)
        ((*(const volatile uint32_t *)RCC_CFGR_ADDRESS >> 3) & 7u);
    if (state->core.clock_source > 4u)
        state->core.clock_source = 5u;
    const uint32_t optr =
        *(const volatile uint32_t *)FLASH_OPTR_ADDRESS;
    const uint8_t rdp = (uint8_t)optr;
    state->core.rdp_state = rdp == 0xAAu ? 0u : rdp == 0x55u ? 1u : 2u;
    state->core.option_modes = (uint8_t)(optr >> 11);
    state->core.boot_mode = (uint8_t)
        (*(const volatile uint32_t *)SYSCFG_CFGR1_ADDRESS & 3u);
    if (state->core.boot_mode == 2u)
        state->core.boot_mode = 3u;
    else if (state->core.boot_mode == 3u)
        state->core.boot_mode = 2u;
    state->core.flash_wait_states = (uint8_t)
        (*(const volatile uint32_t *)FLASH_ACR_ADDRESS & 3u);
    const uint32_t bor = *(const volatile uint32_t *)FLASH_BORCR_ADDRESS;
    state->core.bor_state = (bor & (1u << 5)) != 0u
        ? (uint8_t)(((bor >> 13) & 7u) + 1u) : 0u;
    if (reset_flags & RESET_IWDG_FLAG)
        state->core.reset_source = 3u;
    else if (reset_flags & RESET_WWDG_FLAG)
        state->core.reset_source = 4u;
    else if (reset_flags & RESET_SOFT_FLAG)
        state->core.reset_source = 2u;
    else if (reset_flags & RESET_POWER_FLAG)
        state->core.reset_source = 0u;
    else if (reset_flags & RESET_OPTION_FLAG)
        state->core.reset_source = 5u;
    else if (reset_flags & RESET_PIN_FLAG)
        state->core.reset_source = 1u;
    else
        state->core.reset_source = 6u;
    state->core.edition = state->api->sys_edition;
    state->core.version = state->api->sys_version;
    state->core.build_date = state->api->sys_build_date;
    state->core.build_time = state->api->sys_build_time;
    state->core.build_commit = state->api->sys_build_commit;
    state->core.cpu_mhz = 48u;
    refresh_power(state);
    refresh_temperature(state);


    for (uint16_t index = 0; index < MR_CHANNELS_MAX; ++index) {
        ChannelScanDisplayInfo_t channel;
        if (!K10_CHANNEL_Read(index, 0, &channel))
            continue;
        const uint32_t frequency = channel.rx.Frequency;
        state->channels_used++;
        if (frequency < 3000000u)
            state->channels_hf++;
        else if (frequency >= 10800000u && frequency < 13700000u)
            state->channels_air++;
        else if (frequency < 30000000u)
            state->channels_vhf++;
        else if (frequency <= 58000000u)
            state->channels_uhf++;
        else
            state->channels_other++;

        state->channels_am += channel.modulation == MODULATION_AM;
        state->channels_fm += channel.modulation == MODULATION_FM;
        state->channels_wide += channel.channelBandwidth == BANDWIDTH_WIDE;
        state->channels_narrow += channel.channelBandwidth == BANDWIDTH_NARROW;
        const unsigned rx = K10_CHANNEL_Tone(&channel.rx) >> 24;
        const unsigned tx = K10_CHANNEL_Tone(&channel.tx) >> 24;
        state->channels_ctcss += rx == 1 || tx == 1;
        state->channels_dcs += rx >= 2 || tx >= 2;
        const unsigned list = K10_CHANNEL_ReadScanSelector(index);
        if (list >= 1 && list <= MR_CHANNELS_LIST)
            list_mask |= UINT32_C(1) << (list - 1);
        else if (list == SCAN_LIST_MODE_ALL)
            list_mask = UINT32_MAX;
        BOARD_PowerSenseService();
    }
    while (list_mask) {
        state->lists_used += list_mask & 1u;
        list_mask >>= 1;
    }
}

static void app_sysinfo_collect(struct sysinfo_state *state, unsigned operation)
{
    switch (operation) {
    case 0: load_system_info(state); break;
    case 1: refresh_power(state); break;
    case 2: refresh_memory(state); break;
    case 3: refresh_temperature(state); break;
    }
}
