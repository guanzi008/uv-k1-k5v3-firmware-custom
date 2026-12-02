/* SPDX-License-Identifier: MIT */
#include "goertzel.h"
#include <stdbool.h>

int32_t goertzel_coefficient(double hz, unsigned sample_rate)
{
    const double pi = 3.14159265358979323846;
    double angle = (2.0 * pi) * hz / sample_rate;
    const bool inverse = angle > pi / 2.0;
    if (inverse)
        angle = pi - angle;
    const double square = angle * angle;
    double value = 1.0 / 479001600.0;
    value = -1.0 / 3628800.0 + square * value;
    value = 1.0 / 40320.0 + square * value;
    value = -1.0 / 720.0 + square * value;
    value = 1.0 / 24.0 + square * value;
    value = -1.0 / 2.0 + square * value;
    const int32_t coeff = (int32_t)(32768.0 * (1.0 + square * value) + 0.5);
    return inverse ? -coeff : coeff;
}
