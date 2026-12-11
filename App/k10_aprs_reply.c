/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_aprs_reply.h"

#include <string.h>

#include "driver/py25q16.h"
#include "k10_tx.h"
#include "scheduler.h"

enum {
    REPLY_QUIET = 10,
    REPLY_DEADLINE = 80,
    REPEAT_ACK = 3000,
    RECENT_LIFETIME = 30000,
    DELIVERY_TIMEOUT = 30000,
    DELIVERY_RETRY = 3000,
    DELIVERY_RECHECK = 100,
    DELIVERY_ATTEMPTS = 5,
    REPLY_OPTIONS = 0x1e025,
    REPLY_TEXT = 0x1e0c8,
    REPLY_TEXT_SIZE = 48,
};

enum reply_phase { NONE, ACK, AUTO_TEXT };

struct message_key {
    char sender[10], number[6];
};

struct last_ack {
    struct message_key key;
    uint32_t sent_at;
};

static struct {
    struct message_key key;
    const VFO_Info_t *vfo;
    uint32_t frequency, due, quiet_at;
    uint16_t channel;
    uint8_t address[12], inbox_depth, delay;
    enum reply_phase phase;
} reply;

static struct last_ack recent[4];
static uint8_t replace;

enum delivery_state { NO_DELIVERY, WAITING, DELIVERED, REJECTED };
static struct {
    struct message_key key;
    const VFO_Info_t *vfo;
    uint32_t sent_at, due, frequency;
    uint16_t channel;
    uint8_t local[9], outbox_depth, attempts, length;
    enum delivery_state state;
    uint8_t frame[APRS_FRAME_MAX];
} delivery;

static bool valid_text(const uint8_t *text, const uint8_t *end)
{
    for (; text != end; ++text)
        if (*text < ' ' || *text > '~' || *text == '|' || *text == '~' || *text == '{')
            return false;
    return true;
}

static struct last_ack *find_ack(const struct message_key *key, uint32_t now)
{
    for (unsigned i = 0; i < sizeof recent / sizeof recent[0]; ++i) {
        if (recent[i].key.sender[0] && now - recent[i].sent_at < RECENT_LIFETIME &&
            !strcmp(key->sender, recent[i].key.sender) &&
            !strcmp(key->number, recent[i].key.number))
            return &recent[i];
    }
    return NULL;
}

void K10_APRS_QueueReply(const struct aprs_packet *packet, const uint8_t *info,
                         unsigned length, unsigned inbox_depth, uint32_t now)
{
    if (reply.phase || gRxVfo != gTxVfo || !aprs_valid_addressee(packet->sender))
        return;
    const unsigned sender_length = strlen(packet->sender);
    if (!memcmp(info + 1, packet->sender, sender_length) &&
        (sender_length == 9 || info[1 + sender_length] == ' '))
        return;
    const uint8_t *body = info + 11;
    const uint8_t *end = info + length;
    const uint8_t *marker = memchr(body, '{', end - body);
    if (!marker || marker - body > APRS_MESSAGE_MAX ||
        !aprs_message_number(marker + 1, end - marker - 1u) || !valid_text(body, marker))
        return;

    const unsigned number_length = end - marker - 1u;
    strcpy(reply.key.sender, packet->sender);
    memcpy(reply.key.number, marker + 1, number_length);
    reply.key.number[number_length] = 0;
    const struct last_ack *seen = find_ack(&reply.key, now);
    if (seen && now - seen->sent_at < REPEAT_ACK)
        return;

    uint8_t options[2];
    PY25Q16_ReadBuffer(REPLY_OPTIONS, options, sizeof options);
    reply.delay = seen || options[0] != 1 || options[1] > 60 ||
                  (marker - body >= 3 && !memcmp(body, "AA:", 3))
                  ? UINT8_MAX : options[1];
    reply.vfo = gRxVfo;
    reply.frequency = gRxVfo->pRX->Frequency;
    reply.channel = gRxVfo->CHANNEL_SAVE;
    memcpy(reply.address, info, sizeof reply.address);
    reply.inbox_depth = inbox_depth;
    reply.due = reply.quiet_at = now;
    reply.phase = ACK;
}

void K10_APRS_ReplyHistoryResult(bool stored)
{
    /* The inbox write may be behind an earlier record in the FIFO. */
    if (reply.phase == ACK && reply.inbox_depth && --reply.inbox_depth == 0 && !stored)
        K10_APRS_CancelReply();
    if (delivery.outbox_depth && --delivery.outbox_depth == 0 && !stored)
        delivery.state = NO_DELIVERY;
}

bool K10_APRS_ReplyPending(void)
{
    return reply.phase != NONE;
}

bool K10_APRS_ReplyDue(uint32_t now, bool receive_enabled, bool carrier)
{
    if (!reply.phase)
        return false;
    const int32_t elapsed = (int32_t)(now - reply.due);
    if (elapsed > REPLY_DEADLINE || !receive_enabled || gRxVfo != reply.vfo ||
        gRxVfo->CHANNEL_SAVE != reply.channel || gRxVfo->pRX->Frequency != reply.frequency ||
        !K10_TX_AprsReplyAllowed()) {
        K10_APRS_CancelReply();
        return false;
    }
    if (carrier)
        reply.quiet_at = now;
    return !carrier && !reply.inbox_depth && elapsed >= 0 && now - reply.quiet_at >= REPLY_QUIET;
}

void K10_APRS_SendReply(void)
{
    char text[3 + REPLY_TEXT_SIZE + 1];
    if (!aprs_message_for_local(reply.address, sizeof reply.address)) {
        K10_APRS_CancelReply();
        return;
    }
    if (reply.phase == ACK) {
        memcpy(text, "ack", 3);
        strcpy(text + 3, reply.key.number);
    } else {
        uint8_t enabled;
        PY25Q16_ReadBuffer(REPLY_OPTIONS, &enabled, 1);
        PY25Q16_ReadBuffer(REPLY_TEXT, text + 3, REPLY_TEXT_SIZE);
        unsigned length = 3;
        while (length < sizeof text - 1 && text[length] && (uint8_t)text[length] != UINT8_MAX)
            ++length;
        if (enabled != 1 || length == 3 ||
            !valid_text((const uint8_t *)text + 3, (const uint8_t *)text + length)) {
            K10_APRS_CancelReply();
            return;
        }
        memcpy(text, "AA:", 3);
        text[length] = 0;
    }
    if (!K10_TX_SendAprsReply(reply.key.sender, text))
        K10_APRS_CancelReply();
}

void K10_APRS_ReplyFinished(bool completed)
{
    if (completed && reply.phase == ACK) {
        const uint32_t now = SCHEDULER_GetTick10ms();
        struct last_ack *entry = find_ack(&reply.key, now);
        if (!entry) {
            entry = &recent[replace];
            replace = (replace + 1u) % (sizeof recent / sizeof recent[0]);
        }
        entry->key = reply.key;
        entry->sent_at = now;
        if (reply.delay != UINT8_MAX) {
            reply.phase = AUTO_TEXT;
            reply.quiet_at = now;
            reply.due = now + (reply.delay ? 100u * reply.delay : REPLY_QUIET);
            return;
        }
    }
    K10_APRS_CancelReply();
}

void K10_APRS_CancelReply(void)
{
    reply.phase = NONE;
}

void K10_APRS_TrackDelivery(const char *recipient, const uint8_t *frame, unsigned length,
                            unsigned outbox_depth)
{
    delivery.state = NO_DELIVERY;
    delivery.outbox_depth = outbox_depth;
    delivery.length = 0;
    if (!outbox_depth || !length || length > APRS_FRAME_MAX || length > UINT8_MAX)
        return;

    /* The caller supplies a numbered frame from aprs_message_frame(). */
    struct aprs_packet packet;
    if (!aprs_unpack(&packet, frame, length) || packet.kind != 2)
        return;
    const uint8_t *end = frame + length - 2u;
    const uint8_t *info = frame + packet.info_offset;
    if (info >= end || end - info <= 11)
        return;
    const uint8_t *marker = end;
    for (unsigned i = 0; i < 6 && marker > info + 11; ++i) {
        if (*--marker == '{')
            break;
    }
    if (*marker != '{' || !aprs_message_number(marker + 1, end - marker - 1u))
        return;
    memset(delivery.local, ' ', sizeof delivery.local);
    memcpy(delivery.local, packet.sender, strlen(packet.sender));
    strcpy(delivery.key.sender, recipient);
    memcpy(delivery.key.number, marker + 1, end - marker - 1u);
    delivery.key.number[end - marker - 1u] = 0;
    memcpy(delivery.frame, frame, length);
    delivery.length = length;
    delivery.vfo = gRxVfo;
    delivery.frequency = gRxVfo->pRX->Frequency;
    delivery.channel = gRxVfo->CHANNEL_SAVE;
    delivery.sent_at = SCHEDULER_GetTick10ms();
    delivery.due = delivery.sent_at + DELIVERY_RETRY;
    delivery.attempts = 1;
    delivery.state = WAITING;
}

void K10_APRS_ReceiveReceipt(const char *sender, const uint8_t *info, unsigned length)
{
    const unsigned number = 11u + 3u;
    if (delivery.state != WAITING ||
        SCHEDULER_GetTick10ms() - delivery.sent_at >= DELIVERY_TIMEOUT ||
        length < number ||
        strcmp(sender, delivery.key.sender) ||
        memcmp(info + 1, delivery.local, sizeof delivery.local) ||
        length - number != strlen(delivery.key.number) ||
        memcmp(info + number, delivery.key.number, length - number))
        return;
    delivery.state = info[11] == 'a' ? DELIVERED : REJECTED;
}

bool K10_APRS_DeliveryDue(uint32_t now)
{
    if (delivery.state != WAITING || !delivery.length || !delivery.vfo ||
        delivery.attempts >= DELIVERY_ATTEMPTS || delivery.outbox_depth ||
        now - delivery.sent_at >= DELIVERY_TIMEOUT || (int32_t)(now - delivery.due) < 0 ||
        gRxVfo != delivery.vfo || gRxVfo->CHANNEL_SAVE != delivery.channel ||
        gRxVfo->pRX->Frequency != delivery.frequency)
        return false;
    return true;
}

const uint8_t *K10_APRS_DeliveryFrame(unsigned *length)
{
    if (length)
        *length = delivery.length;
    return delivery.length ? delivery.frame : NULL;
}

void K10_APRS_DeliveryFinished(bool completed)
{
    if (delivery.state != WAITING || !delivery.length)
        return;
    const uint32_t now = SCHEDULER_GetTick10ms();
    if (!completed) {
        delivery.due = now + DELIVERY_RECHECK;
        return;
    }
    if (delivery.attempts < DELIVERY_ATTEMPTS)
        ++delivery.attempts;
    if (delivery.attempts < DELIVERY_ATTEMPTS)
        delivery.due = now + DELIVERY_RETRY;
}

const char *K10_APRS_DeliveryStatus(const char *recipient)
{
    if (delivery.outbox_depth || strcmp(recipient, delivery.key.sender))
        return NULL;
    switch (delivery.state) {
    case DELIVERED: return "已送达";
    case REJECTED: return "对方拒收";
    case WAITING:
        return SCHEDULER_GetTick10ms() - delivery.sent_at < DELIVERY_TIMEOUT &&
               delivery.attempts < DELIVERY_ATTEMPTS ? "待回执" : "未获回执";
    default: return NULL;
    }
}
