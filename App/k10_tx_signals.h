/* SPDX-License-Identifier: MIT */
#ifndef K10_TX_SIGNALS_H
#define K10_TX_SIGNALS_H

#include <stdbool.h>
#include <stdint.h>

void K10_TXSignals_Prepare(bool five, uint8_t ptt_id, uint8_t scrambler, bool cw, uint32_t tone, bool split,
                           bool manual, bool reply, const char *dial);
void K10_TXSignals_Begin(uint32_t now);
bool K10_TXSignals_End(uint32_t now);
bool K10_TXSignals_Poll(uint32_t now, bool dial);
bool K10_TXSignals_Voice(void);
void K10_TXSignals_Stop(void);
void K10_TXSignals_Alarm(void);
void K10_TXSignals_AlarmTail(uint32_t now);

#endif
