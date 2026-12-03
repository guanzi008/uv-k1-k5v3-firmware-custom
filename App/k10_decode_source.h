/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_DECODE_SOURCE_H
#define K10_DECODE_SOURCE_H

#include <stdbool.h>

enum K10_DecodeInput { K10_DECODE_READY, K10_DECODE_WAITING, K10_DECODE_LOST };

const char *K10_DecodeSourceOpen(bool ft8, unsigned pitch);
void K10_DecodeSourceClose(void);
bool K10_DecodeSourceIsSi4732(void);
enum K10_DecodeInput K10_DecodeSourceState(void);

#endif
