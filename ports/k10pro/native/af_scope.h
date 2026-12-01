/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_AF_SCOPE_H
#define K10_AF_SCOPE_H
#include <stdbool.h>
#include <stdint.h>
#define AF_SCOPE_RATE 8000u
#define AF_SCOPE_SAMPLES 480u
#define AF_SCOPE_WIDTH 128u
struct af_scope {
    int16_t samples[AF_SCOPE_SAMPLES];
    int8_t low[AF_SCOPE_WIDTH], high[AF_SCOPE_WIDTH];
    uint32_t next_ms;
    uint16_t count, hz, pp;
    uint8_t spp;
    bool falling, hold, ready, dirty, capturing;
};
void af_scope_reset(struct af_scope *s);
bool af_scope_push(struct af_scope *s,const int16_t *pcm,unsigned n);
void af_scope_analyze(struct af_scope *s);
void af_scope_draw(const struct af_scope *s,uint8_t *fb,uint32_t hz);
#endif
