/* Copyright 2023 Dual Tachyon
 * https://github.com/DualTachyon
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 *     Unless required by applicable law or agreed to in writing, software
 *     distributed under the License is distributed on an "AS IS" BASIS,
 *     WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *     See the License for the specific language governing permissions and
 *     limitations under the License.
 */

#ifndef DRIVER_BACKLIGHT_H
#define DRIVER_BACKLIGHT_H

#include <stdint.h>
#include <stdbool.h>

extern uint16_t gBacklightCountdown_500ms;
extern uint8_t gBacklightBrightness;

#ifdef ENABLE_FEAT_F4HWN
    extern const uint8_t value[11];
#endif

#ifdef ENABLE_FEAT_F4HWN_SLEEP
    extern uint16_t gSleepModeCountdown_500ms;
#endif

void BACKLIGHT_InitHardware();
void BACKLIGHT_UpdateTickless(void);
void BACKLIGHT_TurnOn();
void BACKLIGHT_TurnOff();
bool BACKLIGHT_IsOn();
void BACKLIGHT_SetBrightness(uint8_t brigtness);
void BACKLIGHT_Update(void);
uint8_t BACKLIGHT_GetBrightness(void);
void BACKLIGHT_ForceOff(void);

#ifdef K10PRO_PORT
enum K10_BacklightActivity { K10_LIGHT_IDLE, K10_LIGHT_RX, K10_LIGHT_TX };

void BACKLIGHT_ApplyK10Settings(uint8_t mode, const uint8_t rgb[3]);
unsigned BACKLIGHT_K10Color(unsigned channel);
void BACKLIGHT_K10SetActivity(enum K10_BacklightActivity activity);

/* 原厂 0–10 分别是常灭、1–5 秒、10–30 秒。 */
static inline unsigned BACKLIGHT_K10Seconds(unsigned mode)
{
    return mode <= 5u ? mode : 5u * (mode - 4u);
}
#endif

#endif
