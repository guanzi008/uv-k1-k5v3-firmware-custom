/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_APRS_REPLY_H
#define K10_APRS_REPLY_H

#include "k10/aprs/ax25.h"

void K10_APRS_QueueReply(const struct aprs_packet *packet, const uint8_t *info,
                         unsigned length, unsigned inbox_depth, uint32_t now);
void K10_APRS_ReplyHistoryResult(bool stored);
bool K10_APRS_ReplyPending(void);
bool K10_APRS_ReplyDue(uint32_t now, bool receive_enabled, bool carrier);
void K10_APRS_SendReply(void);
void K10_APRS_ReplyFinished(bool completed);
void K10_APRS_CancelReply(void);
void K10_APRS_TrackDelivery(const char *recipient, const uint8_t *frame, unsigned length,
                            unsigned outbox_depth);
void K10_APRS_ReceiveReceipt(const char *sender, const uint8_t *info, unsigned length);
const char *K10_APRS_DeliveryStatus(const char *recipient);
bool K10_APRS_DeliveryDue(uint32_t now);
const uint8_t *K10_APRS_DeliveryFrame(unsigned *length);
void K10_APRS_DeliveryFinished(bool completed);

#endif
