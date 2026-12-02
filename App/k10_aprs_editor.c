/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_aprs_editor.h"

#include <string.h>

#include "k10/aprs/ax25.h"
#include "k10_aprs_tx.h"
#include "k10_tx.h"
#include "scheduler.h"

enum field { RECIPIENT, MESSAGE, REVIEW };
static enum field field;
static char recipient[10], text[APRS_MESSAGE_MAX + 1];
static uint8_t last_key, offset;
static uint32_t last_tick;
static const char *notice;
static bool requested;

void K10_APRS_EditorOpen(void)
{
    field = RECIPIENT;
    last_key = KEY_INVALID;
    notice = NULL;
    requested = false;
}

static void enter_digit(KEY_Code_t key, char *value, unsigned capacity)
{
    static const char *const letters[] = {
        " 0", "1-./?", "ABC2", "DEF3", "GHI4", "JKL5", "MNO6", "PQRS7", "TUV8", "WXYZ9",
    };
    const char *choices = letters[key];
    if (field == RECIPIENT && key <= 1)
        choices = key == 0 ? "0" : "1-";
    const unsigned length = strlen(value);
    const uint32_t now = SCHEDULER_GetTick10ms();
    if (length && last_key == key && now - last_tick <= 80) {
        const char *previous = strchr(choices, value[length - 1]);
        value[length - 1] = previous && previous[1] ? previous[1] : choices[0];
    } else if (length < capacity) {
        value[length] = choices[0];
        value[length + 1] = 0;
    } else {
        notice = "FULL";
    }
    last_key = key;
    last_tick = now;
}

bool K10_APRS_EditorKey(KEY_Code_t key)
{
    char *value = field == RECIPIENT ? recipient : text;
    notice = NULL;
    switch (key) {
    case KEY_EXIT:
        if (field == RECIPIENT)
            return false;
        --field;
        requested = false;
        break;
    case KEY_MENU:
        if (field == RECIPIENT && !aprs_valid_addressee(recipient))
            notice = "CHECK CALL";
        else if (field == MESSAGE && !text[0])
            notice = "ENTER TEXT";
        else if (field == REVIEW) {
            requested = K10_TX_SendMessage(recipient, text);
            if (!requested)
                notice = "TX BLOCKED";
        } else {
            ++field;
            offset = 0;
        }
        break;
    case KEY_STAR:
        if (field != REVIEW && value[0])
            value[strlen(value) - 1] = 0;
        break;
    case KEY_UP:
        if (field == REVIEW && offset)
            offset -= 12;
        break;
    case KEY_DOWN:
        if (field == REVIEW && offset + 12u < strlen(text))
            offset += 12;
        break;
    case KEY_0 ... KEY_9:
        if (field != REVIEW)
            enter_digit(key, value, field == RECIPIENT ? sizeof(recipient) - 1 : APRS_MESSAGE_MAX);
        return true;
    default:
        break;
    }
    last_key = KEY_INVALID;
    return true;
}

const char *K10_APRS_EditorTitle(void)
{
    if (notice)
        return notice;
    if (field == REVIEW)
        return requested ? K10_APRS_MessageResult() : "MENU SEND";
    return field == RECIPIENT ? "TO CALL" : "TEXT";
}

const char *K10_APRS_EditorText(void)
{
    if (field == RECIPIENT)
        return recipient;
    if (field == REVIEW)
        return text + offset;
    const unsigned length = strlen(text);
    return length > 24 ? text + length - 24 : text;
}

const char *K10_APRS_EditorRecipient(void)
{
    return field == REVIEW ? recipient : NULL;
}
