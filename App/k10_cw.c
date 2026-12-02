/* SPDX-License-Identifier: MIT */
/* Morse timing and Goertzel state update derived from uv-k10pro-firmware
 * v7/src/cw.c and v7/src/goertzel.h.
 * Copyright (c) 2026 UV-K10 Pro firmware contributors. */
#include "k10_cw.h"

#include <limits.h>
#include <string.h>

#include "app/chFrScanner.h"
#include "app/scanner.h"
#include "audio.h"
#include "driver/gpio.h"
#include "functions.h"
#include "k10_audio.h"
#include "k10_broadcast.h"
#include "k10_rx.h"
#include "misc.h"
#include "scheduler.h"

enum { CW_WINDOW = 80, WINDOW_MS = 10, NO_SAMPLE_TICKS = 10, TEXT_CAPACITY = 38 };

static const char morse[128] = {
    [2] = 'E', [3] = 'T', [4] = 'I', [5] = 'A', [6] = 'N', [7] = 'M',
    [8] = 'S', [9] = 'U', [10] = 'R', [11] = 'W', [12] = 'D', [13] = 'K', [14] = 'G', [15] = 'O',
    [16] = 'H', [17] = 'V', [18] = 'F', [20] = 'L', [22] = 'P', [23] = 'J',
    [24] = 'B', [25] = 'X', [26] = 'C', [27] = 'Y', [28] = 'Z', [29] = 'Q',
    [32] = '5', [33] = '4', [35] = '3', [39] = '2', [47] = '1',
    [48] = '6', [56] = '7', [60] = '8', [62] = '9', [63] = '0',
    [42] = '+', [49] = '=', [50] = '/', [54] = '(', [76] = '?',
    [85] = '.', [94] = '\'', [97] = '-', [107] = '!', [109] = ')',
    [115] = ',', [120] = ':', [106] = ';', [82] = '"',
};

static struct {
    int32_t coefficients[3];
    int32_t recent[3][2];
    uint32_t last_block;
    uint16_t run, dit;
    uint8_t samples, edges, code, length;
    bool active, mark, word, letter_in_gap, changed;
    char text[TEXT_CAPACITY + 1];
} cw;
static unsigned wpm = 20, pitch;
static const char *error;

static int32_t coefficient(unsigned hz)
{
    /* Q16 angle 2*pi*hz/8000 and Q24 cosine. The eighth-order polynomial
     * differs by at most one Q14 unit over the 200-1700 Hz filter range. */
    const uint32_t angle = (hz * 51472u + 500u) / 1000u;
    const int32_t squared = ((uint64_t)angle * angle + 32768u) >> 16;
    int32_t cosine = 416; /* 1/40320 */
    cosine = -23302 + ((int64_t)cosine * squared >> 16); /* -1/720 */
    cosine = 699051 + ((int64_t)cosine * squared >> 16); /* 1/24 */
    cosine = -8388608 + ((int64_t)cosine * squared >> 16); /* -1/2 */
    cosine = 16777216 + ((int64_t)cosine * squared >> 16);
    return (cosine + 256) >> 9;
}

static inline int32_t multiply_q14(int32_t sample, int32_t coeff)
{
    return (sample >> 14) * coeff + (((sample & 16383) * coeff + 8192) >> 14);
}

static void emit(char value)
{
    if (cw.length == TEXT_CAPACITY) {
        --cw.length;
        memmove(cw.text, cw.text + 1, cw.length);
    }
    cw.text[cw.length++] = value;
    cw.text[cw.length] = 0;
    cw.changed = true;
}

static void detect(bool tone)
{
    if (cw.mark == tone) {
        cw.edges = 0;
        if (cw.run < UINT16_MAX)
            ++cw.run;
    } else if (++cw.edges == 2) {
        /* Two consecutive windows confirm each edge. */
        if (cw.mark) {
            const unsigned duration = cw.run * WINDOW_MS;
            if (duration >= cw.dit / 2u)
                cw.code = cw.code < 64 && duration <= 5u * cw.dit
                    ? 2u * cw.code + (duration >= 2u * cw.dit) : sizeof(morse);
        } else {
            if (cw.word)
                emit(' ');
            cw.word = cw.letter_in_gap = false;
        }
        cw.mark = tone;
        cw.edges = 0;
        cw.run = 2;
    }
    if (cw.mark || cw.edges)
        return;
    const unsigned gap = cw.run * WINDOW_MS;
    if (gap >= 2u * cw.dit && cw.code != 1) {
        const char value = cw.code < sizeof(morse) ? morse[cw.code] : 0;
        emit(value ? value : '?');
        cw.code = 1;
        cw.letter_in_gap = true;
    }
    if (gap >= 5u * cw.dit && cw.letter_in_gap)
        cw.word = true;
}

static void decode(const int16_t *samples, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        const int32_t sample = samples[i] >> 4;
        for (unsigned filter = 0; filter < 3; ++filter) {
            int32_t *state = cw.recent[filter];
            const int32_t next = sample + multiply_q14(state[0], cw.coefficients[filter]) - state[1];
            state[1] = state[0];
            state[0] = next;
        }
        if (++cw.samples != CW_WINDOW)
            continue;
        uint64_t power[3];
        for (unsigned filter = 0; filter < 3; ++filter) {
            int32_t *state = cw.recent[filter];
            const int32_t q1 = state[0], q2 = state[1];
            const int64_t energy = (int64_t)q1 * q1 + (int64_t)q2 * q2 -
                                   (int64_t)q1 * multiply_q14(q2, cw.coefficients[filter]);
            power[filter] = energy > 0 ? energy : 0;
            state[0] = state[1] = 0;
        }
        cw.samples = 0;
        detect(power[0] >= 25600 && 2 * power[0] > 3 * (power[1] + power[2]));
    }
}

bool K10_CW_Start(void)
{
    if (cw.active)
        return true;
    error = "RECEIVER BUSY";
    if (gCurrentFunction == FUNCTION_TRANSMIT || gMonitor || gScanStateDir != SCAN_OFF ||
        gCssBackgroundScan || SCANNER_IsScanning() || K10_Broadcast_Active() ||
        K10_Audio_Active() || GPIO_IsPttPressed())
        return false;

    AUDIO_AudioPathOff();
    gEnableSpeaker = false;
    VFO_Info_t settings = *gRxVfo;
    settings.Modulation = MODULATION_CW;
    settings.SquelchLevel = 0;
    settings.StockSignaling = 0;
    K10_RX_Configure(&settings);
    if (!K10_RX_IsTuned()) {
        RADIO_SetupRegisters(true);
        error = "TUNE ERROR";
        return false;
    }
    BK4819_WriteRegister(BK4819_REG_3F, 0);
    pitch = K10_RX_CwPitch() / 10u * 10u;
    memset(&cw, 0, sizeof(cw));
    cw.coefficients[0] = coefficient(pitch);
    cw.coefficients[1] = coefficient(pitch - 200u);
    cw.coefficients[2] = coefficient(pitch + 200u);
    cw.code = 1;
    cw.dit = 1200u / wpm;
    if (!K10_Audio_Start()) {
        RADIO_SetupRegisters(true);
        error = "ADC UNAVAILABLE";
        return false;
    }
    cw.last_block = SCHEDULER_GetTick10ms();
    cw.active = true;
    error = NULL;
    FUNCTION_Init();
    FUNCTION_Select(FUNCTION_FOREGROUND);
    return true;
}

void K10_CW_Stop(void)
{
    if (!cw.active)
        return;
    cw.active = false;
    K10_Audio_Stop();
    RADIO_SetupRegisters(true);
}

bool K10_CW_Poll(void)
{
    if (!cw.active)
        return false;
    int16_t samples[K10_AUDIO_SAMPLES];
    const int count = K10_Audio_Take(samples);
    const uint32_t now = SCHEDULER_GetTick10ms();
    if (count < 0 || (!count && now - cw.last_block >= NO_SAMPLE_TICKS)) {
        K10_CW_Stop();
        error = count < 0 ? "DMA OVERRUN" : "ADC NO SAMPLES";
        return true;
    }
    if (!count)
        return false;
    cw.last_block = now;
    cw.changed = false;
    decode(samples, count);
    return cw.changed;
}

bool K10_CW_Active(void) { return cw.active; }
void K10_CW_SetWpm(unsigned speed)
{
    if (speed >= 8 && speed <= 35 && !cw.active)
        wpm = speed;
}
unsigned K10_CW_Wpm(void) { return wpm; }
unsigned K10_CW_Pitch(void) { return pitch; }
const char *K10_CW_Text(void) { return cw.text; }
const char *K10_CW_Status(void) { return error; }
