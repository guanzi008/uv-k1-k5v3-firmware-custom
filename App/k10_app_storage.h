/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_APP_STORAGE_H
#define K10_APP_STORAGE_H

#include <stdbool.h>
#include <stdint.h>

bool K10_APP_Recover(void);
void K10_APP_Cancel(void);
unsigned K10_APP_Command(uint32_t session, uint8_t *body, unsigned size);
bool K10_APP_SaveHeader(uint32_t address, const uint8_t *sector);

#endif
