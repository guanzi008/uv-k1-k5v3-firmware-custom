/* SPDX-License-Identifier: MIT */
#ifndef K10_PORT_BRIDGE_H
#define K10_PORT_BRIDGE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "driver/keyboard.h"
#include "driver/st7565.h"

_Static_assert(LCD_WIDTH == 128 && LCD_HEIGHT == 64 && FRAME_LINES == 7,
               "upstream framebuffer ABI changed");
_Static_assert(KEY_0 == 0 && KEY_9 == 9 && KEY_MENU == 10 && KEY_UP == 11 &&
               KEY_DOWN == 12 && KEY_EXIT == 13 && KEY_STAR == 14 &&
               KEY_F == 15 && KEY_PTT == 16 && KEY_INVALID == 19,
               "upstream key ABI changed");

KEY_Code_t k10_legacy_key(uint8_t native);
void k10_ui_clear(void);
void k10_ui_text(unsigned page, unsigned x, const char *text);
bool k10_ui_present(void);

#define K10_CHANNEL_COUNT 999u
#define K10_VFO_COUNT 14u
#define K10_RECORD_SIZE 64u
#define K10_ATTRIBUTE_BASE 0x11000u
#define K10_VFO_BASE 0x10000u
enum k10_record_status {
    K10_RECORD_OK, K10_RECORD_UNUSED, K10_RECORD_IO, K10_RECORD_ARGUMENT
};
struct k10_record {
    uint8_t raw[K10_RECORD_SIZE];
    uint8_t attribute, band, mode, step;
    uint32_t rx_10hz, offset_10hz;
};
/* OK means only the attribute's low nibble is <7; actual enabled band
 * and frequency validity are intentionally not inferred. */
enum k10_record_status k10_read_channel(unsigned index, struct k10_record *out);
enum k10_record_status k10_read_vfo(unsigned band, unsigned side, struct k10_record *out);
void k10_ascii_name(const struct k10_record *record, char out[11]);
const char *k10_mode_name(uint8_t mode);

struct k10_cursor { unsigned slot; bool vfo; };
/* Returns true only when the selected record changes. No PTT/side actions. */
bool k10_navigate(struct k10_cursor *cursor, uint8_t native);

enum k10_rf_pin { K10_RF_SCK=5, K10_RF_SDATA=6, K10_RF_CS=9 };
struct k10_rf_io {
    void *context;
    void (*level)(void *, enum k10_rf_pin, bool);
    void (*output)(void *, bool);
    bool (*sample)(void *);
    void (*delay)(void *);
};
/* Caller owns setup/timing/exclusive access. No RF write API. */
bool k10_rf_read(const struct k10_rf_io *io, uint8_t reg, uint16_t *out);
/* Optional diagnostic backend, disabled by default. */
bool k10_rf_probe(uint8_t reg, uint16_t *out);
#endif
