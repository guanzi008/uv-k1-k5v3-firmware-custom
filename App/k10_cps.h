/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_CPS_H
#define K10_CPS_H

#include <stdbool.h>
#include <stdint.h>

enum K10_BT_State {
    K10_BT_OFF,
    K10_BT_WAIT,
    K10_BT_READY,
    K10_BT_LINKED,
};

enum {
    K10_CPS_CONFIG_RF = 1u,
    K10_CPS_CONFIG_GENERAL = 2u,
    K10_CPS_CONFIG_BOOKMARKS = 4u,
    K10_CPS_CONFIG_SCAN = 8u,
};

struct k10_cps_stream {
    uint8_t frame[152];
    uint16_t received, reply_length;
    uint32_t session;
    char module_version[17];
    uint8_t bluetooth;
    bool connected, whitened;
};

void K10_CPS_Reset(struct k10_cps_stream *stream, enum K10_BT_State bluetooth);
void K10_CPS_Receive(struct k10_cps_stream *stream, uint8_t byte);
#ifdef K10PRO_APRS_NOTIFICATIONS
enum { K10_CPS_APRS_REPORT_BYTES = 128 };
void K10_CPS_ReportAprs(struct k10_cps_stream *stream, const uint8_t *packet, unsigned length);
#endif
bool K10_CPS_AccessAllowed(void);
bool K10_CPS_TakeMemoryChanges(void);
uint8_t K10_CPS_TakeConfigChanges(void);
#ifdef ENABLE_USB
void K10_CPS_PollUsb(void);
bool K10_CPS_UsbHasInput(void);
#endif

#endif
