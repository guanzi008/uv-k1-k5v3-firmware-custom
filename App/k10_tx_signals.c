/* SPDX-License-Identifier: MIT */
/* Chip recipes and timing fields from uv-k10pro-firmware v7/board/tx_signals.c.
 * Copyright (c) 2026 UV-K10 Pro firmware contributors. */
#include "k10_tx_signals.h"

#include <string.h>

#include "audio.h"
#include "driver/keyboard.h"
#include "driver/py25q16.h"
#include "k10_signaling.h"

enum { WAIT = 0xfe, FINISH = 0xff, SPEAKER = 0xfd, DIAL_1750 = 16 };
struct command { uint8_t reg; uint16_t value; };

static const struct command roger[] = {
    {0x21, 0x06fd}, {0x24, 0x8c2e}, {0x50, 0xbb18}, {0x47, 0x6042}, {0x70, 0xc300}, {0x30, 0xc3fa},
    {WAIT, 50}, {0x71, 0x142a}, {0x50, 0x3b18}, {WAIT, 80},
    {0x50, 0xbb18}, {0x71, 0x1c3b}, {0x50, 0x3b18}, {WAIT, 80}, {FINISH, 0}
};
static const struct command fsk_roger[] = {
    {0x47, 0x6042}, {0x58, 0x37c3}, {0x72, 0x3065}, {0x70, 0x00c3}, {0x5d, 0x0d00},
    {0x59, 0x8068}, {0x59, 0x0068}, {0x5a, 0x5555}, {0x5b, 0x55aa}, {0x5c, 0xaa30},
    {0x5f, 0xf1a2}, {0x5f, 0x7446}, {0x5f, 0x61a4}, {0x5f, 0x7071},
    {0x5f, 0x4e8a}, {0x5f, 0xe044}, {0x5f, 0xea84}, {WAIT, 20}, {0x59, 0x0868},
    {WAIT, 180}, {0x59, 0x0068}, {0x70, 0}, {0x58, 0}, {FINISH, 0}
};
static const struct command call_tone[] = {
    {0x50, 0x3b18}, {WAIT, 2}, {SPEAKER, 1}, {WAIT, 40}, {0x50, 0xbb18}, {WAIT, 20},
    {0x50, 0x3b18}, {WAIT, 40}, {0x50, 0xbb18}, {WAIT, 20}, {0x71, 0x3269},
    {0x50, 0x3b18}, {WAIT, 40}, {0x50, 0xbb18}, {SPEAKER, 0}, {FINISH, 0}
};

enum phase { VOICE, LEAD, SYMBOL, GAP, ROGER, CALL_LEAD, CALL, TAIL, DIAL_LEAD, DIAL };
static struct {
    const struct command *command;
    uint32_t due;
    uint16_t word[15], pre, first, normal, gap, special, tail;
    uint8_t script[2][14], length[2], index, ending_tone, scrambler;
    uint8_t observed_key, stable_key, key_ticks, dialing;
    enum phase phase;
    bool five, sidetone, tx_end, digital_tail, call, cw, reply;
} sound;

static unsigned ticks(unsigned milliseconds)
{
    return (milliseconds + 9u) / 10u;
}

static unsigned interval(unsigned value, unsigned minimum, unsigned fallback)
{
    return value >= minimum && value <= 1000u ? value : fallback;
}

static unsigned code_of(uint8_t character, bool five)
{
    if (character >= '0' && character <= '9')
        return character - '0';
    if (character >= 'A' && character <= (five ? 'E' : 'D'))
        return character - 'A' + 10u;
    if (five && character == '*')
        return 14;
    if (!five && (character == '*' || character == '#'))
        return character == '*' ? 14 : 15;
    return UINT8_MAX;
}

void K10_TXSignals_Prepare(bool five, uint8_t ptt_id, uint8_t scrambler, bool cw, uint32_t tone, bool split,
                           bool manual, bool reply, const char *dial)
{
    memset(&sound, 0, sizeof(sound));
    sound.five = five;
    sound.scrambler = scrambler;
    sound.cw = cw;
    sound.reply = reply;
    sound.observed_key = sound.stable_key = sound.dialing = KEY_INVALID;
    uint8_t general[0x13];
    PY25Q16_ReadBuffer(0x13019u, general, sizeof(general));
    sound.sidetone = general[0x12] == 1;
    if (!cw) {
        sound.ending_tone = !reply && general[0] <= 2 ? general[0] : 0;
        sound.call = manual && general[4] == 1;
        if (general[2] == 1 && general[1] <= 10)
            sound.tail = split && general[1] <= 3 ? 100u * general[1] : 350u;
        sound.digital_tail = (tone >> 24) >= CODE_TYPE_DIGITAL;
    }

    if (five) {
        uint16_t custom[15];
        const uint16_t *frequencies = K10_SIGNAL_FiveFrequencies(custom);
        for (unsigned i = 0; i < 15; ++i)
            sound.word[i] = (frequencies[i] * 258111u + 12500u) / 25000u;
    }
    if (reply)
        ptt_id = PTT_ID_TX_UP;
    else if (dial)
        ptt_id |= PTT_ID_TX_UP;
    if (cw || !ptt_id || ptt_id > PTT_ID_BOTH)
        return;

    uint16_t durations[8], special;
    uint8_t repeat;
    PY25Q16_ReadBuffer(0x13068u, durations, sizeof(durations));
    PY25Q16_ReadBuffer(0x13042u, &special, sizeof(special));
    PY25Q16_ReadBuffer(0x13050u, &repeat, 1);
    repeat = repeat >= 'A' && repeat <= 'E' ? code_of(repeat, true) : 14;
    sound.pre = interval(durations[five], 30, 300);
    sound.first = interval(durations[2 + five], 30, 50);
    sound.normal = interval(durations[4 + five], 30, 50);
    sound.gap = interval(durations[6 + five], five ? 0 : 30, five ? 0 : 50);
    sound.special = interval(special, 30, 50);
    for (unsigned end = 0; end < 2; ++end) {
        if (!(ptt_id & (1u << end)))
            continue;
        uint8_t raw[14];
        if (dial && !end) {
            memset(raw, 0, sizeof(raw));
            memcpy(raw, dial, strnlen(dial, sizeof(raw)));
        } else {
            PY25Q16_ReadBuffer(0x13088u + 32u * end + 16u * five, raw, sizeof(raw));
            if (code_of(raw[0], five) == UINT8_MAX)
                memcpy(raw, end ? "654321" : "123456", 7);
        }
        unsigned previous = UINT8_MAX;
        for (unsigned index = 0; index < sizeof(raw); ++index) {
            const unsigned symbol = code_of(raw[index], five);
            if (symbol == UINT8_MAX)
                break;
            const bool repeated = five && symbol == previous;
            sound.script[end][sound.length[end]++] = repeated ? repeat : symbol;
            previous = repeated ? UINT8_MAX : symbol;
        }
    }
}

static void set_scrambler(unsigned level)
{
    const uint16_t mode = BK4819_ReadRegister(BK4819_REG_31);
    BK4819_WriteRegister(BK4819_REG_31, (mode & ~2u) | (level ? 2u : 0u));
    BK4819_WriteRegister(BK4819_REG_2B, level ? 1 : 0);
    if (level)
        BK4819_WriteRegister(BK4819_REG_71, 0x68dcu + 1032u * (level - 1u));
}

static void voice(bool ending)
{
    AUDIO_AudioPathOff();
    BK4819_EnterTxMute();
    BK4819_WriteRegister(BK4819_REG_47, 0x6042);
    BK4819_WriteRegister(BK4819_REG_70, 0);
    BK4819_WriteRegister(BK4819_REG_24, 0);
    BK4819_K10TxModulator(false);
    if (!ending && !sound.cw && !sound.reply) {
        set_scrambler(sound.scrambler);
        BK4819_ExitTxMute();
    }
}

static void setup_tones(bool five, bool sidetone, bool pair)
{
    BK4819_EnterTxMute();
    set_scrambler(0);
    BK4819_WriteRegister(BK4819_REG_21, five ? 0x06fd : 0x06d8);
    BK4819_WriteRegister(BK4819_REG_24, five ? 0x8c2e : 0x8c7e);
    BK4819_WriteRegister(BK4819_REG_47, sidetone ? 0x6342 : 0x6042);
    BK4819_WriteRegister(BK4819_REG_70, pair ? 0xc3c3 : 0xc300);
    BK4819_K10TxModulator(true);
    if (sidetone)
        AUDIO_AudioPathOn();
}

static void play(unsigned code)
{
    static const uint16_t rows[] = {7196, 7950, 8796, 9715};
    static const uint16_t cols[] = {12482, 13793, 15249, 16860};
    static const uint8_t position[] = {13, 0, 1, 2, 4, 5, 6, 8, 9, 10, 3, 7, 11, 15, 12, 14};
    const uint16_t low = code == DIAL_1750 ? 18067 : sound.five ? sound.word[code] : rows[position[code] / 4u];
    BK4819_WriteRegister(BK4819_REG_71, low);
    if (!sound.five && code < DIAL_1750)
        BK4819_WriteRegister(BK4819_REG_72, cols[position[code] % 4u]);
    BK4819_ExitTxMute();
}

void K10_TXSignals_Begin(uint32_t now)
{
    if (sound.length[0]) {
        sound.phase = LEAD;
        if (sound.sidetone)
            AUDIO_AudioPathOn();
        sound.due = now + ticks(sound.sidetone && sound.pre < 60 ? 60 : sound.pre);
    } else if (sound.call) {
        sound.phase = CALL_LEAD;
        sound.due = now + 30;
    } else if (sound.scrambler) {
        set_scrambler(sound.scrambler);
    }
}

static bool end_tail(uint32_t now)
{
    voice(true);
    if (!sound.tail)
        return false;
    BK4819_WriteRegister(sound.digital_tail ? BK4819_REG_52 : BK4819_REG_07,
                        sound.digital_tail ? 0x828f : 0x046f);
    BK4819_WriteRegister(BK4819_REG_51, sound.digital_tail ? 0x8040 : 0x9040);
    sound.phase = TAIL;
    sound.due = now + ticks(sound.tail);
    return true;
}

void K10_TXSignals_Alarm(void)
{
    setup_tones(true, false, false);
    BK4819_WriteRegister(BK4819_REG_47, 0x6342);
    BK4819_WriteRegister(BK4819_REG_50, 0xbb18);
    BK4819_WriteRegister(BK4819_REG_71, 5162);
    BK4819_ExitTxMute();
}

void K10_TXSignals_AlarmTail(uint32_t now)
{
    if (!end_tail(now)) {
        sound.phase = TAIL;
        sound.due = now;
    }
}

static bool end_symbols(uint32_t now)
{
    if (!sound.length[1])
        return end_tail(now);
    setup_tones(sound.five, sound.sidetone, !sound.five);
    sound.phase = SYMBOL;
    sound.index = 0;
    sound.due = now + (sound.sidetone ? 6 : 0);
    return true;
}

bool K10_TXSignals_End(uint32_t now)
{
    if (!(sound.ending_tone || sound.length[1] || sound.tail))
        return false;
    sound.tx_end = true;
    voice(true);
    if (sound.ending_tone) {
        sound.phase = ROGER;
        sound.command = sound.ending_tone == 1 ? roger : fsk_roger;
        sound.due = now;
        return true;
    }
    return end_symbols(now);
}

static bool script_poll(uint32_t now)
{
    for (;;) {
        const struct command step = *sound.command++;
        switch (step.reg) {
        case WAIT:
            sound.due = now + ticks(step.value);
            return true;
        case FINISH:
            return false;
        case SPEAKER:
            if (step.value)
                AUDIO_AudioPathOn();
            else
                AUDIO_AudioPathOff();
            break;
        case BK4819_REG_30:
            BK4819_K10TxModulator(step.value == 0xc3fa);
            break;
        default:
            BK4819_WriteRegister(step.reg, step.value);
            break;
        }
    }
}

static void dial_keys(uint32_t now)
{
    const unsigned key = KEYBOARD_Poll();
    if (key != sound.observed_key) {
        sound.observed_key = key;
        sound.key_ticks = 1;
        return;
    }
    if (key == sound.stable_key || ++sound.key_ticks < 3)
        return;
    sound.stable_key = key;
    if (sound.dialing != KEY_INVALID) {
        sound.phase = VOICE;
        sound.dialing = KEY_INVALID;
        voice(false);
    }
    const bool burst = key == KEY_SIDE2;
    if (key > (sound.five ? KEY_STAR : KEY_F) && !burst)
        return;
    sound.dialing = burst ? DIAL_1750 : key;
    setup_tones(sound.five || burst, sound.sidetone, !sound.five && !burst);
    sound.phase = DIAL_LEAD;
    sound.due = now + 5;
}

bool K10_TXSignals_Poll(uint32_t now, bool dial)
{
    if (dial && (sound.phase == VOICE || sound.phase == DIAL_LEAD || sound.phase == DIAL))
        dial_keys(now);
    if ((int32_t)(now - sound.due) < 0)
        return true;
    switch (sound.phase) {
    case CALL_LEAD:
        setup_tones(true, false, false);
        BK4819_WriteRegister(BK4819_REG_71, 0x3c7e);
        sound.phase = CALL;
        sound.command = call_tone;
        sound.due = now + 5;
        return true;
    case ROGER:
    case CALL:
        if (script_poll(now))
            return true;
        if (sound.phase == ROGER)
            return end_symbols(now);
        voice(false);
        sound.phase = VOICE;
        return true;
    case LEAD:
        setup_tones(sound.five, sound.sidetone, !sound.five);
        sound.phase = SYMBOL;
        break;
    case GAP:
        if (sound.gap)
            BK4819_EnterTxMute();
        ++sound.index;
        sound.phase = SYMBOL;
        sound.due = now + ticks(sound.gap);
        if (sound.gap)
            return true;
        break;
    case DIAL_LEAD:
        play(sound.dialing);
        sound.phase = DIAL;
        return true;
    case TAIL:
        return false;
    case VOICE:
    case DIAL:
        return true;
    case SYMBOL:
        break;
    }
    if (sound.index == sound.length[sound.tx_end]) {
        if (sound.tx_end)
            return end_tail(now);
        voice(false);
        sound.phase = sound.call ? CALL_LEAD : VOICE;
        sound.due = now + 8;
        return true;
    }
    const unsigned code = sound.script[sound.tx_end][sound.index];
    play(code);
    const unsigned interval = !sound.tx_end && !sound.index ? sound.first :
        !sound.five && code >= 14 ? sound.special : sound.normal;
    sound.phase = GAP;
    sound.due = now + ticks(interval);
    return true;
}

bool K10_TXSignals_Voice(void)
{
    return sound.phase == VOICE;
}

void K10_TXSignals_Stop(void)
{
    AUDIO_AudioPathOff();
    BK4819_WriteRegister(BK4819_REG_59, 0x0068);
    BK4819_WriteRegister(BK4819_REG_58, 0);
    BK4819_WriteRegister(BK4819_REG_70, 0);
    BK4819_WriteRegister(BK4819_REG_24, 0);
}
