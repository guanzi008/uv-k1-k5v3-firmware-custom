/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_bands.h"

const uint32_t K10_StockBandLimits[K10_STOCK_BAND_COUNT][2] = {
    {2500000, 7600000}, {10800000, 13599990}, {13600000, 17399990},
    {17400000, 34999990}, {35000000, 39999990}, {40000000, 46999990},
    {47000000, 58000000},
};

unsigned K10_CHANNEL_StockBand(uint32_t frequency)
{
    for (unsigned band = 0; band < K10_STOCK_BAND_COUNT; ++band)
        if (frequency >= K10_StockBandLimits[band][0] && frequency <= K10_StockBandLimits[band][1])
            return band;
    return K10_STOCK_BAND_COUNT;
}
