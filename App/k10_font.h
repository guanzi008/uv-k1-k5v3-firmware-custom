/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_FONT_H
#define K10_FONT_H

#include <stdbool.h>
#include <stdint.h>

bool K10_FONT_ChannelName(uint16_t channel, unsigned start, unsigned end, unsigned page, bool tall);
bool K10_FONT_GroupName(unsigned group, unsigned start, unsigned end, unsigned page, bool tall);
void K10_FONT_DrawText(const char *text, unsigned length, unsigned start, unsigned end,
                       unsigned page, bool tall);

#endif
