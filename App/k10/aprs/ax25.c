/* SPDX-License-Identifier: MIT */
/* Derived from uv-k10pro-firmware v7.
 * Copyright (c) 2026 UV-K10 Pro firmware contributors. */
#include "ax25.h"

#include <string.h>

#include "driver/py25q16.h"

static unsigned decimal_bytes(uint8_t *out, unsigned value, unsigned width)
{
    unsigned used = 0;
    do {
        out[used++] = (uint8_t)('0' + value % 10u);
        value /= 10u;
    } while (value || used < width);
    for (unsigned i = 0; i < used / 2u; ++i) {
        uint8_t saved = out[i];
        out[i] = out[used - 1u - i];
        out[used - 1u - i] = saved;
    }
    return used;
}

static bool aprs_valid_coordinate(uint32_t x, unsigned max_degrees)
{
    return x <= max_degrees * 1000000u && x / 10000u % 100u < 60u;
}

static void field(char *to, const uint8_t *from, unsigned size)
{
    unsigned n = 0;
    while (n < size && from[n] && from[n] != 0xff) {
        to[n] = (char)from[n];
        ++n;
    }
    to[n] = 0;
}

void aprs_load_config(struct aprs_config *c)
{
    uint8_t raw[0xa0];
    PY25Q16_ReadBuffer(0x1e000u, raw, sizeof raw);
    memset(c, 0, sizeof *c);
    /* 原厂配置的固定位置按 NMEA 度分储存。+6 是 NOR 图标表中的编号。 */
    memcpy(&c->fixed.altitude_m, raw + 0x14, 4);
    memcpy(&c->fixed.latitude, raw + 0x18, 4);
    memcpy(&c->fixed.longitude, raw + 0x1c, 4);
    c->fixed.ns = raw[0x20] == 'S' ? 'S' : 'N';
    c->fixed.ew = raw[0x21] == 'W' ? 'W' : 'E';
    c->source_ssid = raw[14] <= 15 ? raw[14] : 0;
    c->destination_ssid = raw[15] <= 15 ? raw[15] : 0;
    c->position_source = raw[5] <= 2 ? raw[5] : 1;
    c->auto_valid = raw[5] <= 2 && raw[3] <= 60 && raw[0x24] <= 1 &&
                    (raw[5] != 1 || ((raw[0x20] == 'N' || raw[0x20] == 'S') &&
                                      (raw[0x21] == 'E' || raw[0x21] == 'W')));
    c->mice = raw[0x24] == 1;
    c->monitor = raw[8] != 0;
    c->message_id = raw[4] != 0;
    c->delay_ms = raw[12] | ((unsigned)raw[13] << 8);
    if (c->delay_ms < 30 || c->delay_ms > 1000)
        c->delay_ms = 300;
    field(c->source, raw + 0x28, 6);
    field(c->destination, raw + 0x30, 6);
    if (raw[0x30] == 0xff)
        strcpy(c->destination, "APQSK8");
    field(c->path, raw + 0x38, 48);
    field(c->comment, raw + 0x70, 48);
    unsigned symbol = raw[6] <= 147 ? raw[6] : 1;
    PY25Q16_ReadBuffer(0xa4b00u + 24u * symbol, c->symbol, 2);
}

uint16_t aprs_fcs(const uint8_t *data, unsigned length)
{
    uint16_t crc = 0xffff;
    while (length--) {
        crc ^= *data++;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0x8408u : 0);
    }
    return (uint16_t)~crc;
}

static bool valid_call(const char *call, unsigned size)
{
    if (!size || size > 6)
        return false;
    for (unsigned i = 0; i < size; ++i)
        if (!(call[i] >= '0' && call[i] <= '9') && !(call[i] >= 'A' && call[i] <= 'Z'))
            return false;
    return true;
}

bool aprs_message_number(const uint8_t *number, unsigned length)
{
    if (length < 1 || length > 5)
        return false;
    for (unsigned i = 0; i < length; ++i) {
        const unsigned c = number[i];
        if ((c < '0' || c > '9') && (c < 'A' || c > 'Z') && (c < 'a' || c > 'z'))
            return false;
    }
    return true;
}

bool aprs_message_for_local(const uint8_t *info, unsigned length)
{
    if (length <= 11 || info[0] != ':' || info[10] != ':')
        return false;
    uint8_t number;
    char raw[6], callsign[9];
    PY25Q16_ReadBuffer(0x1e028u, raw, sizeof(raw));
    PY25Q16_ReadBuffer(0x1e00eu, &number, 1);
    unsigned count = 0;
    while (count < sizeof(raw) && raw[count] && (uint8_t)raw[count] != 0xff)
        ++count;
    if (!valid_call(raw, count))
        return false;
    memset(callsign, ' ', sizeof(callsign));
    memcpy(callsign, raw, count);
    if (number && number <= 15) {
        callsign[count++] = '-';
        decimal_bytes((uint8_t *)callsign + count, number, 1);
    }
    return !memcmp(info + 1, callsign, sizeof(callsign));
}

static bool address(uint8_t *frame, const char *call, unsigned size, unsigned ssid)
{
    if (!valid_call(call, size) || ssid > 15)
        return false;
    if (!frame) return true;
    for (unsigned i = 0; i < 6; ++i) {
        char c = i < size ? call[i] : ' ';
        frame[i] = (uint8_t)(c << 1);
    }
    frame[6] = (uint8_t)(0x60u | ssid << 1);
    return true;
}

/* 编辑时核验与实际组帧使用同一个地址解析器。返回逗号或结尾的位置。 */
static const char *path_address(const char *p, uint8_t *dest)
{
    const char *call = p;
    while (*p && *p != '-' && *p != ',') ++p;
    unsigned length = (unsigned)(p - call), ssid = 0;
    if (*p == '-') {
        ++p;
        if (*p < '0' || *p > '9') return NULL;
        do {
            ssid = ssid * 10u + (unsigned)(*p++ - '0');
            if (ssid > 15) return NULL;
        } while (*p >= '0' && *p <= '9');
    }
    return (!*p || *p == ',') && address(dest,call,length,ssid) ? p : NULL;
}

static unsigned header(uint8_t *frame, const struct aprs_config *c)
{
    if (!address(frame, c->destination, strlen(c->destination), c->destination_ssid) ||
        !address(frame + 7, c->source, strlen(c->source), c->source_ssid))
        return 0;
    unsigned size = 14;
    const char *p = c->path;
    while (*p && size < 70) {
        if (*p == ',') {
            ++p;
            continue;
        }
        p = path_address(p,frame + size);
        if (!p) return 0;
        size += 7;
    }
    frame[size - 1] |= 1;
    frame[size++] = 3;
    frame[size++] = 0xf0;
    return size;
}

static unsigned finish(uint8_t *frame, unsigned size)
{
    uint16_t crc = aprs_fcs(frame, size);
    frame[size++] = (uint8_t)crc;
    frame[size++] = (uint8_t)(crc >> 8);
    return size;
}

bool aprs_valid_addressee(const char *recipient)
{
    const char *end = path_address(recipient, NULL);
    const char *ssid = strchr(recipient, '-');
    return end && !*end && end - recipient <= 9 && (!ssid || ssid[1] != '0');
}

unsigned aprs_message_frame(uint8_t frame[APRS_FRAME_MAX], const struct aprs_config *c,
                            const char *recipient, const char *text, uint16_t sequence)
{
    const unsigned length = strlen(text);
    if (!length || length > APRS_MESSAGE_MAX || !aprs_valid_addressee(recipient))
        return 0;
    for (unsigned i = 0; i < length; ++i)
        if ((uint8_t)text[i] < ' ' || (uint8_t)text[i] > '~')
            return 0;
    unsigned n = header(frame, c);
    if (!n)
        return 0;
    frame[n++] = ':';
    memset(frame + n, ' ', 9);
    memcpy(frame + n, recipient, strlen(recipient));
    n += 9;
    frame[n++] = ':';
    memcpy(frame + n, text, length);
    n += length;
    if (c->message_id) {
        frame[n++] = '{';
        n += decimal_bytes(frame + n, sequence, 1);
    }
    return finish(frame, n);
}

static unsigned mice_position(uint8_t *frame, unsigned n, const struct aprs_position *p, const char sym[2])
{
    /* 0x08004FD4 把六位纬度放入目的地址栏，含南北、经度偏置和东西三个标志位。 */
    unsigned latitude = p->latitude / 100u, degrees = p->longitude / 1000000u;
    bool offset[] = {true, false, true, p->ns == 'N', degrees < 10 || degrees >= 100, p->ew == 'W'};
    for (unsigned i = 6; i--;) {
        frame[i] = (uint8_t)(2u * ((offset[i] ? 80u : 48u) + latitude % 10u));
        latitude /= 10u;
    }
    frame[6] = 0x30; /* 原厂 Mic-E 目的 SSID 字节。 */
    frame[n++] = '\'';
    unsigned minute = p->longitude / 10000u % 100u;
    frame[n++] = (uint8_t)(degrees < 10 ? degrees + 118 : degrees < 100 ? degrees + 28 :
                           degrees < 110 ? degrees + 108 : degrees - 72);
    frame[n++] = (uint8_t)(minute + (minute < 10 ? 88 : 28));
    frame[n++] = (uint8_t)(28 + p->longitude / 100u % 100u);
    unsigned tens = p->speed / 10u;
    frame[n++] = (uint8_t)(tens + (tens < 20 ? 108 : 28));
    frame[n++] = (uint8_t)(32 + (p->speed % 10u) * 10u + p->course / 100u);
    frame[n++] = (uint8_t)(28 + p->course % 100u);
    frame[n++] = sym[1];
    frame[n++] = sym[0];
    unsigned altitude = p->altitude_m + 10000u;
    frame[n++] = (uint8_t)(33 + altitude / (91u * 91u));
    frame[n++] = (uint8_t)(33 + altitude / 91u % 91u);
    frame[n++] = (uint8_t)(33 + altitude % 91u);
    frame[n++] = '}';
    return n;
}

static unsigned degrees_field(uint8_t *out, uint32_t value, unsigned width, char hemisphere)
{
    unsigned n = decimal_bytes(out, value / 10000u, width);
    out[n++] = '.';
    n += decimal_bytes(out + n, (value % 10000u + 50u) / 100u, 2);
    out[n++] = hemisphere;
    return n;
}

unsigned aprs_position_frame(uint8_t frame[APRS_FRAME_MAX], const struct aprs_config *c, const struct aprs_position *p)
{
    unsigned n = header(frame, c);
    if (!n || !aprs_valid_coordinate(p->latitude, 90) || !aprs_valid_coordinate(p->longitude, 180) ||
        (p->ns != 'N' && p->ns != 'S') || (p->ew != 'E' && p->ew != 'W') ||
        p->altitude_m > 300000 || p->course > 360 || p->speed > 799 ||
        (unsigned char)c->symbol[0] < 32 || (unsigned char)c->symbol[0] > 126 ||
        (unsigned char)c->symbol[1] < 32 || (unsigned char)c->symbol[1] > 126)
        return 0;
    if (c->mice)
        return finish(frame, mice_position(frame, n, p, c->symbol));
    frame[n++] = '!';
    n += degrees_field(frame + n, p->latitude, 4, p->ns);
    frame[n++] = c->symbol[0];
    n += degrees_field(frame + n, p->longitude, 5, p->ew);
    frame[n++] = c->symbol[1];
    n += decimal_bytes(frame + n, p->course, 3);
    frame[n++] = '/';
    n += decimal_bytes(frame + n, p->speed, 3);
    memcpy(frame + n, "/A=", 3);
    n += 3;
    n += decimal_bytes(frame + n, p->altitude_m * 328u / 100u, 6);
    unsigned comment = strlen(c->comment);
    memcpy(frame + n, c->comment, comment);
    return finish(frame, n + comment);
}

static bool mice_text(char *text, const uint8_t *destination, const uint8_t *info, unsigned size)
{
    if (size < 9)
        return false;
    uint32_t latitude = 0;
    for (unsigned i = 0; i < 6; ++i) {
        unsigned c = destination[i] >> 1;
        unsigned digit = c >= 'P' && c <= 'Y' ? c - 'P' :
                         c >= 'A' && c <= 'J' ? c - 'A' : c - '0';
        if (digit > 9)
            return false;  /* 位置信息有意模糊时保留原始数据，不制造坐标。 */
        latitude = 10u * latitude + digit;
    }
    if (info[1] < 28 || info[2] < 28 || info[3] < 28 || info[3] > 127)
        return false;
    unsigned degree = info[1] - 28u + ((destination[4] & 0x80u) ? 100u : 0u);
    if (degree >= 180 && degree <= 189)
        degree -= 80;
    else if (degree >= 190 && degree <= 199)
        degree -= 190;
    /* 原厂编码器在 100–109 度段发出 208–217（多加 100），新旧帧均可接收。 */
    else if (degree >= 280 && degree <= 289)
        degree -= 180;
    unsigned minutes = info[2] - 28u;
    if (minutes >= 60)
        minutes -= 60;
    uint32_t longitude = degree * 1000000u + minutes * 10000u + (info[3] - 28u) * 100u;
    latitude *= 100u;
    if (!aprs_valid_coordinate(latitude, 90) || !aprs_valid_coordinate(longitude, 180))
        return false;
    uint8_t *line = (uint8_t *)text;
    unsigned n = degrees_field(line, latitude, 4, (destination[3] & 0x80u) ? 'N' : 'S');
    line[n++] = ' ';
    n += degrees_field(line + n, longitude, 5, (destination[5] & 0x80u) ? 'W' : 'E');
    if (info[4] >= 28 && info[5] >= 28 && info[6] >= 28) {
        unsigned knots = (info[4] - 28u) * 10u + (info[5] - 28u) / 10u;
        unsigned course = ((info[5] - 28u) % 10u) * 100u + info[6] - 28u;
        line[n++] = ' ';
        n += decimal_bytes(line + n, course % 400u, 3);
        line[n++] = '/';
        n += decimal_bytes(line + n, knots % 800u, 3);
        memcpy(line + n, " KT", 3);
        n += 3;
    }
    unsigned alt = size > 9 && (info[9] == '>' || info[9] == ']') ? 10u : 9u;
    if (size >= alt + 4 && info[alt + 3] == '}' &&
        info[alt] >= 33 && info[alt] <= 123 && info[alt + 1] >= 33 && info[alt + 1] <= 123 &&
        info[alt + 2] >= 33 && info[alt + 2] <= 123) {
        int meters = (int)((info[alt] - 33) * 8281 + (info[alt + 1] - 33) * 91 + info[alt + 2] - 33) - 10000;
        line[n++] = ' ';
        if (meters < 0) {
            line[n++] = '-';
            meters = -meters;
        }
        n += decimal_bytes(line + n, (unsigned)meters, 1);
        line[n++] = 'M';
    }
    line[n] = 0;
    return true;
}

bool aprs_unpack(struct aprs_packet *packet, const uint8_t *frame, unsigned n)
{
    if (n < 19 || n > APRS_FRAME_MAX || aprs_fcs(frame, n - 2) !=
        (uint16_t)(frame[n - 2] | (uint16_t)frame[n - 1] << 8))
        return false;
    unsigned i = 0;
    do {
        if (i >= 70 || i + 7u + 5u > n || (i == 0 && (frame[6] & 1u)))
            return false;
        i += 7;
    } while (!(frame[i - 1] & 1u));
    if (frame[i] != 3 || frame[i + 1] != 0xf0)
        return false;
    unsigned used = 0;
    for (unsigned j = 7; j < 13 && frame[j] != (' ' << 1); ++j)
        packet->sender[used++] = (char)(frame[j] >> 1);
#ifdef K10PRO_APRS_REPLY
    if (!valid_call(packet->sender, used))
        return false;
    for (unsigned j = 7; j < 7 + used; ++j)
        if (frame[j] & 1u)
            return false;
    for (unsigned j = 7 + used; j < 13; ++j)
        if (frame[j] != (' ' << 1))
            return false;
#endif
    unsigned ssid = (frame[13] >> 1) & 15u;
    if (ssid) {
        packet->sender[used++] = '-';
        used += decimal_bytes((uint8_t *)packet->sender + used, ssid, 1);
    }
    packet->sender[used] = 0;
    unsigned bytes = n - i - 4u;
    const uint8_t *info = frame + i + 2;
    packet->info_offset = (uint8_t)(i + 2);
    switch (*info) {
    case '!': packet->kind = bytes > 1 && info[1] == '!' ? 5 : 0; break;
    case '=': case '/': case '@': packet->kind = 0; break;
    case '\'': case '`': packet->kind = 1; break;
    case ':': packet->kind = 2; break;
    case ';': packet->kind = 3; break;
    case ')': packet->kind = 4; break;
    case '#': case '*': case '_': packet->kind = 5; break;
    case '$': packet->kind = bytes > 1 && (info[1] == 'G' || info[1] == 'B') ? 6 : 5; break;
    case '>': packet->kind = 7; break;
    default: packet->kind = UINT8_MAX; break;
    }
    if ((*info == '\'' || *info == '`') && mice_text(packet->text, frame, info, bytes))
        return true;
    if (bytes > sizeof packet->text - 1)
        bytes = sizeof packet->text - 1;
    for (unsigned j = 0; j < bytes; ++j) {
        uint8_t ch = frame[i + 2 + j];
        packet->text[j] = ch >= 32 && ch <= 126 ? (char)ch : '.';
    }
    packet->text[bytes] = 0;
    return true;
}
