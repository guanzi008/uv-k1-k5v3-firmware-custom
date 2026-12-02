/* SPDX-License-Identifier: MIT */
/* Five-tone tables and stock call matching derived from uv-k10pro-firmware
 * v7/board/signaling.c, Copyright (c) 2026 UV-K10 Pro firmware contributors.
 * See ports/k10pro/K10-LICENSE. */
#include "k10_signaling.h"

#include <string.h>

#include "driver/py25q16.h"
#include "k10_channels.h"
#include "k10_rx.h"
#include "misc.h"
#include "scheduler.h"

enum { SYMBOL_TICKS = 250, HALF_SECOND_TICKS = 50, SYMBOL_CAPACITY = 16 };

static const uint16_t standard_frequencies[][15] = {
    {600, 741, 882, 1023, 1164, 1305, 1446, 1587, 1728, 1869, 2151, 2433, 2010, 2292, 459},
    {1981, 1124, 1197, 1275, 1358, 1446, 1540, 1640, 1747, 1860, 1055, 930, 2247, 991, 2110},
    {1981, 1124, 1197, 1275, 1358, 1446, 1540, 1640, 1747, 1860, 2400, 930, 2247, 991, 2110},
    {2400, 1060, 1160, 1270, 1400, 1530, 1670, 1830, 2000, 2200, 2800, 810, 970, 885, 2600},
    {2400, 1060, 1160, 1270, 1400, 1530, 1670, 1830, 2000, 2200, 885, 810, 740, 680, 970},
};

/* At each CHI 8.01.49 threshold the coefficient drops by one. Store the
 * low byte of each threshold and index it by the upper frequency byte. */
static const uint8_t threshold_groups[] = {0, 0, 5, 16, 31, 49, 70, 93, 117, 142, 165, 187, 207, 224, 234};
static const uint8_t threshold_edges[] = {
    103, 141, 176, 208, 238, 11, 38, 64, 89, 113, 136, 158, 180, 201, 222, 242,
    5, 25, 43, 62, 80, 98, 115, 132, 149, 166, 182, 198, 214, 230, 245, 4,
    20, 35, 49, 64, 79, 93, 107, 121, 135, 149, 163, 176, 190, 203, 216, 230,
    243, 0, 12, 25, 38, 51, 63, 76, 88, 101, 113, 125, 137, 149, 161, 173,
    185, 197, 209, 221, 232, 244, 0, 11, 23, 34, 46, 57, 68, 80, 91, 102,
    113, 124, 136, 147, 158, 169, 180, 191, 202, 213, 224, 235, 245, 0, 11, 22,
    33, 43, 54, 65, 76, 86, 97, 108, 118, 129, 140, 150, 161, 171, 182, 193,
    203, 214, 224, 235, 245, 0, 10, 21, 32, 42, 53, 63, 74, 84, 95, 105,
    116, 126, 137, 147, 158, 168, 179, 190, 200, 211, 221, 232, 243, 253, 8, 18,
    29, 40, 50, 61, 72, 83, 93, 104, 115, 126, 136, 147, 158, 169, 180, 191,
    202, 213, 224, 235, 246, 1, 12, 23, 35, 46, 57, 69, 80, 91, 103, 114,
    126, 137, 149, 160, 172, 184, 196, 208, 220, 231, 244, 0, 12, 24, 36, 49,
    61, 74, 86, 99, 111, 124, 137, 150, 163, 176, 190, 203, 217, 230, 244, 2,
    16, 30, 44, 58, 73, 87, 102, 117, 132, 148, 163, 179, 195, 211, 227, 244,
    5, 22, 39, 57, 75, 93, 112, 131, 151, 171,
};

static struct {
    enum K10_SIGNAL_Mode mode;
    bool forced, changed, matched, received;
    char repeat, last, wildcard, delimiter, local[3];
    char digits[SYMBOL_CAPACITY + 1], caller[9];
    uint8_t length, hold, response, ring;
    uint32_t digit_at, closed_at;
#ifdef K10PRO_TX
    bool reply_pending, reply_ready;
#endif
} signal;
#ifdef K10PRO_TX
static bool keep_call;
#endif

static uint8_t five_coefficient(uint16_t hz)
{
    const unsigned group = hz / 256u;
    unsigned first = threshold_groups[group], last = threshold_groups[group + 1u];
    while (first < last) {
        const unsigned mid = first + (last - first) / 2u;
        if ((uint8_t)hz < threshold_edges[mid])
            last = mid;
        else
            first = mid + 1u;
    }
    return 124u - first;
}

static bool special(char c, bool five)
{
    return (c >= 'A' && c <= (five ? 'E' : 'D')) || (!five && (c == '*' || c == '#'));
}

const uint16_t *K10_SIGNAL_FiveFrequencies(uint16_t custom[15])
{
    uint8_t profile;
    PY25Q16_ReadBuffer(0x13052u, &profile, 1);
    if (profile < ARRAY_SIZE(standard_frequencies))
        return standard_frequencies[profile];
    if (profile == ARRAY_SIZE(standard_frequencies)) {
        PY25Q16_ReadBuffer(0x130d8u, custom, 15u * sizeof(*custom));
        for (unsigned i = 0; i < 15; ++i)
            if (custom[i] < 350 || custom[i] > 3500)
                return standard_frequencies[0];
        return custom;
    }
    return standard_frequencies[0];
}

void K10_SIGNAL_Stop(void)
{
#ifdef K10PRO_TX
    if (keep_call) {
        signal.mode = K10_SIGNAL_OFF;
        signal.length = signal.last = 0;
        signal.digits[0] = 0;
        signal.changed = signal.reply_pending = signal.reply_ready = false;
        return;
    }
#endif
    if (signal.digits[0] || signal.caller[0])
        gUpdateDisplay = true;
    memset(&signal, 0, sizeof(signal));
}

static void read_call_settings(bool five)
{
    uint8_t raw[0x43];
    PY25Q16_ReadBuffer(0x13040u, raw, sizeof(raw));
    signal.delimiter = !raw[0] || special(raw[0], false) ? raw[0] : '*';
    const char repeat = raw[0x10], wildcard = raw[0x20u + 2u * five];
    signal.repeat = special(repeat, true) ? repeat : 'E';
    signal.wildcard = special(wildcard, five) ? wildcard : 'A';
    const unsigned hold = raw[0x24u + five];
    signal.hold = hold <= 60 ? hold : 10;
    const uint8_t *local = raw + 0x38u + 8u * five;
    bool valid = true;
    for (unsigned i = 0; i < 3; ++i)
        valid &= local[i] >= '0' && local[i] <= '9';
    memcpy(signal.local, valid ? (const char *)local : "123", sizeof(signal.local));

    PY25Q16_ReadBuffer(0x1302cu, &signal.response, 1);
    if (signal.response > 3)
        signal.response = 1;
}

uint16_t K10_SIGNAL_Configure(const VFO_Info_t *vfo)
{
    uint8_t policy;
    PY25Q16_ReadBuffer(0x19002u, &policy, 1);
    if (policy != 1 && (vfo->Modulation != MODULATION_FM || !(vfo->StockSignaling & K10_SIGNAL_CHANNEL)))
        return 0;

    const bool five = (vfo->StockSignaling & K10_SIGNAL_FIVE) != 0;
    signal.mode = five ? K10_SIGNAL_5TONE : K10_SIGNAL_DTMF;
    signal.forced = policy == 1;
    read_call_settings(five);

    if (five) {
        uint16_t custom[15];
        const uint16_t *frequency = K10_SIGNAL_FiveFrequencies(custom);
        for (unsigned i = 0; i < 15; ++i)
            BK4819_WriteRegister(BK4819_REG_09, (i << 12) | five_coefficient(frequency[i]));
        BK4819_WriteRegister(BK4819_REG_21, 0x06fd);
        BK4819_WriteRegister(BK4819_REG_24, 0x8c2e);
    } else {
        BK4819_K10LoadDtmfCoefficients();
        BK4819_WriteRegister(BK4819_REG_21, 0x06d8);
        BK4819_WriteRegister(BK4819_REG_24, 0x8c7e);
    }
    return BK4819_REG_3F_DTMF_5TONE_FOUND;
}

void K10_SIGNAL_Decode(void)
{
    if (signal.mode == K10_SIGNAL_OFF)
        return;
    const uint16_t word = BK4819_ReadRegister(BK4819_REG_0B);
    if (word == UINT16_MAX)
        return;
    const unsigned code = (word >> 8) & 15u;
    static const char alphabet[] = "0123456789ABCD*#";
    char symbol = alphabet[code];
    if (signal.mode == K10_SIGNAL_5TONE) {
        if (code == 15)
            return;
        if (code == 14)
            symbol = 'E';
        const char previous = signal.last;
        if (symbol == previous)
            return;
        signal.last = symbol;
        if (symbol == signal.repeat && previous)
            symbol = previous;
    }
    if (signal.length == SYMBOL_CAPACITY) {
        --signal.length;
        memmove(signal.digits, signal.digits + 1, signal.length);
    }
    signal.digits[signal.length++] = symbol;
    signal.digits[signal.length] = 0;
    const uint32_t now = SCHEDULER_GetTick10ms();
    signal.digit_at = now - now % HALF_SECOND_TICKS;
    signal.changed = true;
    gUpdateDisplay = true;
}

static void identify_caller(bool five, const char *code)
{
    for (unsigned i = 0; i < 16; ++i) {
        uint8_t record[24];
        PY25Q16_ReadBuffer(0x1a000u + (five ? 0x800u : 0u) + i * sizeof(record), record, sizeof(record));
        if (!memcmp(record + 16, code, 3) && record[0] && record[0] != UINT8_MAX) {
            unsigned size = 0;
            while (size < 8 && record[size] && record[size] != UINT8_MAX)
                ++size;
            memcpy(signal.caller, record, size);
            signal.caller[size] = 0;
            return;
        }
    }
    memcpy(signal.caller, code, 3);
    signal.caller[3] = 0;
}

static void match_call(void)
{
    const bool five = signal.mode == K10_SIGNAL_5TONE;
    const bool separator = !five && signal.delimiter;
    const unsigned needed = separator ? 7u : 6u;
    if (signal.forced || signal.length < needed ||
        !memcmp(signal.digits + signal.length - 2u, "AB", 2))
        return;
    const char *selected = signal.digits + signal.length - needed;
    for (unsigned i = 0; i < 3; ++i)
        if (selected[i] != signal.local[i] && selected[i] != signal.wildcard)
            return;
    if (separator && selected[3] != signal.delimiter)
        return;

    signal.matched = true;
    signal.ring = signal.response & 1u ? 20 : 0;
#ifdef K10PRO_TX
    signal.reply_pending = (signal.response & 2u) && !memcmp(selected, signal.local, 3);
#endif
    identify_caller(five, selected + needed - 3u);
    gUpdateDisplay = true;
}

bool K10_SIGNAL_QualifyAudio(bool qualified, bool scanning)
{
    if (signal.mode == K10_SIGNAL_OFF)
        return qualified;

    const uint32_t now = SCHEDULER_GetTick10ms();
    if (signal.length && now - signal.digit_at >= SYMBOL_TICKS) {
        signal.length = signal.last = 0;
        signal.digits[0] = 0;
        signal.changed = false;
        gUpdateDisplay = true;
    }
    if (signal.changed && qualified) {
        signal.changed = false;
        if (!signal.matched && !scanning)
            match_call();
    }
    if (signal.matched && !qualified) {
        if (signal.received)
            signal.closed_at = now - now % HALF_SECOND_TICKS;
        if (!signal.hold || now - signal.closed_at >= (2u * signal.hold + 1u) * HALF_SECOND_TICKS) {
            signal.matched = false;
            signal.ring = 0;
            signal.caller[0] = 0;
            gUpdateDisplay = true;
        }
    }
    signal.received = qualified;
    return qualified && (scanning || signal.matched);
}

void K10_SIGNAL_Ring500ms(void)
{
    if (signal.ring && --signal.ring % 3u == 0)
        K10_RX_RequestRing();
}

void K10_SIGNAL_DismissRing(void)
{
    signal.ring = 0;
    K10_RX_DismissRing();
}

const char *K10_SIGNAL_Text(void)
{
    return signal.caller[0] ? signal.caller : signal.digits;
}

const char *K10_SIGNAL_Prefix(void)
{
    if (signal.caller[0])
        return "CALL ";
    return signal.mode == K10_SIGNAL_5TONE ? "5T " : "DTMF ";
}

#ifdef K10PRO_TX
void K10_SIGNAL_CarrierClosed(void)
{
    signal.reply_ready = signal.reply_pending;
}

bool K10_SIGNAL_TakeReply(char text[15])
{
    if (!signal.reply_ready)
        return false;
    signal.reply_pending = signal.reply_ready = false;
    memcpy(text, signal.local, 3);
    unsigned end = 3;
    if (signal.mode == K10_SIGNAL_DTMF && signal.delimiter)
        text[end++] = signal.delimiter;
    memcpy(text + end, "AAAAA", 6);
    return true;
}

void K10_SIGNAL_KeepCall(bool keep)
{
    keep_call = keep;
}
#endif
