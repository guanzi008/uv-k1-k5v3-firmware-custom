/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_BROADCAST_FRONTEND_H
#define K10_BROADCAST_FRONTEND_H

#include <stdbool.h>
#include <stdint.h>

/* K10 Pro has both receivers on PB8/PB9. Ordinary FM uses BK1080;
 * Si4732 supplies the FM spectrum and LW/MW/SW/SSB tools. */
enum broadcast_chip {
    BROADCAST_CHIP_NONE, BROADCAST_CHIP_BK1080, BROADCAST_CHIP_SI4732
};
enum broadcast_chip broadcast_frontend_current(void);
bool broadcast_frontend_is_bk(void);
bool broadcast_frontend_fm_prepare(void);
bool broadcast_frontend_si_prepare(void);
bool broadcast_frontend_fm_tune(uint16_t frequency);
/* No settings/NOR writes. PB7 calls this best-effort and always resets. */
bool broadcast_frontend_power_down(void);

#endif
