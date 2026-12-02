/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_APRS_EDITOR_H
#define K10_APRS_EDITOR_H

#include "driver/keyboard.h"

void K10_APRS_EditorOpen(void);
bool K10_APRS_EditorKey(KEY_Code_t key);
const char *K10_APRS_EditorTitle(void);
const char *K10_APRS_EditorText(void);
const char *K10_APRS_EditorRecipient(void);

#endif
