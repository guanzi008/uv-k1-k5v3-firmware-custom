/* SPDX-License-Identifier: MIT */
#ifndef K10_APRS_AX25_H
#define K10_APRS_AX25_H

#include <stdbool.h>
#include <stdint.h>

#define APRS_FRAME_MAX 256
#define APRS_MESSAGE_MAX 67

struct aprs_position {
    uint32_t latitude, longitude, altitude_m;
    uint16_t speed, course;
    char ns, ew;
};

struct aprs_config {
    struct aprs_position fixed;
    uint16_t delay_ms;
    uint8_t source_ssid, destination_ssid, position_source;
    bool mice, monitor, auto_valid, message_id;
    char symbol[2], source[7], destination[7], path[49], comment[49];
};

struct aprs_packet {
    char sender[10], text[81];
    uint8_t kind, info_offset;
};

struct aprs_modulator {
    const uint8_t *data;
    uint8_t length, cursor, bit, ones, flags, stage;
    bool space;
};

struct aprs_demodulator {
    uint8_t frame[APRS_FRAME_MAX];
    int16_t history[7];
    uint16_t length;
    uint8_t sample, phase, window, count, ones, byte, bits;
    bool active, tone, previous;
};

void aprs_load_config(struct aprs_config *config);
uint16_t aprs_fcs(const uint8_t *data, unsigned length);
bool aprs_message_for_local(const uint8_t *info, unsigned length);
bool aprs_message_number(const uint8_t *number, unsigned length);
bool aprs_unpack(struct aprs_packet *packet, const uint8_t *frame, unsigned length);
unsigned aprs_position_frame(uint8_t frame[APRS_FRAME_MAX], const struct aprs_config *config,
                             const struct aprs_position *position);
bool aprs_valid_addressee(const char *recipient);
unsigned aprs_message_frame(uint8_t frame[APRS_FRAME_MAX], const struct aprs_config *config,
                            const char *recipient, const char *text, uint16_t sequence);
void aprs_modulator_start(struct aprs_modulator *tx, const uint8_t *data, unsigned length, uint16_t delay_ms);
uint16_t aprs_modulator_step(struct aprs_modulator *tx);
unsigned aprs_receive_sample(struct aprs_demodulator *rx, int16_t sample, struct aprs_packet *packet);

#endif
