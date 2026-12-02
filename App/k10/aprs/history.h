/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_APRS_HISTORY_H
#define K10_APRS_HISTORY_H

#include "ax25.h"

enum aprs_history {
    APRS_REPORTS,
    APRS_INBOX,
    APRS_OUTBOX,
};

unsigned aprs_history_count(enum aprs_history ring);
bool aprs_history_read(enum aprs_history ring, unsigned age, struct aprs_packet *packet);
/* Depth after a successful enqueue, or zero when the record was not queued. */
unsigned aprs_history_queue(enum aprs_history ring, const char *station, unsigned kind,
                            const uint8_t *frame, unsigned wire_length);
bool aprs_history_pending(void);
bool aprs_history_flush(void);

#endif
