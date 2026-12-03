/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_decode_source.h"

#include <stddef.h>

#include "app/chFrScanner.h"
#include "app/scanner.h"
#include "app/fm.h"
#include "audio.h"
#include "driver/bk4819.h"
#include "driver/gpio.h"
#include "functions.h"
#include "k10_audio.h"
#include "k10_broadcast.h"
#include "k10_rx.h"
#include "misc.h"

static enum { SOURCE_NONE, SOURCE_BK4829, SOURCE_SI4732 } source;

const char *K10_DecodeSourceOpen(bool ft8, unsigned pitch)
{
    if (source != SOURCE_NONE || gCurrentFunction == FUNCTION_TRANSMIT || gMonitor ||
        gScanStateDir != SCAN_OFF || gCssBackgroundScan || SCANNER_IsScanning() ||
        K10_Audio_Active() || GPIO_IsPttPressed())
        return "接收机忙";

    if (K10_Broadcast_Active()
#ifdef ENABLE_FMRADIO_EMBEDDED
        || gFmRadioMode
#endif
    ) {
        if (!K10_Broadcast_DecodeStart(ft8, pitch))
            return "Si4732未就绪";
        source = SOURCE_SI4732;
        return NULL;
    }

    AUDIO_AudioPathOff();
    gEnableSpeaker = false;
    VFO_Info_t settings = *gRxVfo;
    settings.Modulation = ft8 ? MODULATION_USB : MODULATION_CW;
    settings.SquelchLevel = 0;
    settings.StockSignaling = 0;
    K10_RX_Configure(&settings);
    if (!K10_RX_IsTuned()) {
        RADIO_SetupRegisters(true);
        return "调谐失败";
    }
    BK4819_WriteRegister(BK4819_REG_3F, 0);
    FUNCTION_Init();
    FUNCTION_Select(FUNCTION_FOREGROUND);
    source = SOURCE_BK4829;
    return NULL;
}

void K10_DecodeSourceClose(void)
{
    if (source == SOURCE_SI4732)
        K10_Broadcast_DecodeStop();
    else if (source == SOURCE_BK4829)
        RADIO_SetupRegisters(true);
    source = SOURCE_NONE;
}

bool K10_DecodeSourceIsSi4732(void)
{
    return source == SOURCE_SI4732;
}

enum K10_DecodeInput K10_DecodeSourceState(void)
{
    if (source == SOURCE_BK4829)
        return K10_DECODE_READY;
    if (source != SOURCE_SI4732 || !K10_Broadcast_DecodeActive())
        return K10_DECODE_LOST;
    return K10_Broadcast_DecodeReady() ? K10_DECODE_READY : K10_DECODE_WAITING;
}
