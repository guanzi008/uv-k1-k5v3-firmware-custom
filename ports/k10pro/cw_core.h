/* SPDX-License-Identifier: MIT */
#ifndef K10_CW_CORE_H
#define K10_CW_CORE_H
#include <stdint.h>
#include <stdbool.h>
#define K10_CW_TEXT_CAP 96u
struct k10_cw {
    uint32_t last, edge, candidate_at, dropped;
    uint16_t dot_ms, threshold, samples[3], code;
    uint8_t index, depth, gap;
    bool down, candidate, seeded, stuck, have_text;
    char text[K10_CW_TEXT_CAP+1u];
    unsigned length;
};
/* Input is the uncalibrated 9-bit RSSI count. Threshold and hysteresis are
 * in raw counts, not dBm. Call roughly every 10 ms; >50ms resets partial
 * symbols, never bridges a scheduling hole. No RF/audio side effects. */
bool k10_cw_init(struct k10_cw *d,uint16_t dot_ms,uint16_t threshold,uint32_t now);
void k10_cw_sample(struct k10_cw *d,uint16_t raw,uint32_t now);
#endif
