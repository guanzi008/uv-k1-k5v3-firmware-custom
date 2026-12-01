/* SPDX-License-Identifier: MIT */
#ifndef K10_RF_CONTRACT_H
#define K10_RF_CONTRACT_H
#include "bridge.h"
struct k10_rf_metrics { uint16_t rssi; uint8_t noise, glitch; };
struct k10_rf_reg { uint8_t reg; uint16_t value; };
#define K10_RF_INIT_COUNT 50u
/* Stock execution facts. Plans are data only, not hardware write APIs.
 * In particular REG33 board controls and PA setup must be reviewed on hardware. */
extern const struct k10_rf_reg k10_stock_init[K10_RF_INIT_COUNT];
extern const struct k10_rf_reg k10_stock_three_write[3];
void k10_rf_split_word(uint32_t raw, struct k10_rf_reg pair[2]);
void k10_rf_decode_metrics(uint16_t r67,uint16_t r65,uint16_t r63,struct k10_rf_metrics *out);
bool k10_rf_read_metrics(struct k10_rf_metrics *out);
#endif
