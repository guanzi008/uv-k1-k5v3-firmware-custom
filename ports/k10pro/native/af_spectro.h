/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_AF_SPECTRO_H
#define K10_AF_SPECTRO_H
#include <stdbool.h>
#include <stdint.h>
#define AF_SPEC_BINS 64u
#define AF_SPEC_ROWS 40u
#define AF_SPEC_INPUT 480u
struct af_spectro {
    uint8_t level[AF_SPEC_BINS], peak[AF_SPEC_BINS]; /* attenuation from fixed digital reference */
    uint8_t history[AF_SPEC_ROWS][AF_SPEC_BINS/2u];
    uint8_t head, rows, range;
    uint16_t first_hz, second_hz;
    bool valid;
};
void af_spectro_reset(struct af_spectro *s);
void af_spectro_feed(struct af_spectro *s,const int16_t pcm[AF_SPEC_INPUT]);
void af_spectro_draw(const struct af_spectro *s,uint8_t *fb,bool sono,bool hold);
#endif
