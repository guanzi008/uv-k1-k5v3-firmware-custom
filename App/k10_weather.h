/* SPDX-License-Identifier: Apache-2.0 */
#ifndef K10_WEATHER_H
#define K10_WEATHER_H

#include <stdbool.h>
#include <stdint.h>

enum K10_WeatherMode { K10_WEATHER_OFF, K10_WEATHER_WATCH, K10_WEATHER_RECEIVE };

enum K10_WeatherMode K10_WeatherPoll(void);
void K10_WeatherReset(void);
bool K10_WeatherAlert(void);
bool K10_WeatherAcknowledge(void);
uint16_t K10_WeatherChannel(unsigned side);

#endif
