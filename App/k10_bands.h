/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_BANDS_H
#define K10_BANDS_H

#include <stdint.h>

enum { K10_STOCK_BAND_COUNT = 7 };
extern const uint32_t K10_StockBandLimits[K10_STOCK_BAND_COUNT][2];
unsigned K10_CHANNEL_StockBand(uint32_t frequency);

#endif
