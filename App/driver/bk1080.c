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

#include "bk1080.h"
#ifdef K10PRO_PORT
    #include "driver/bk4819.h"
#endif
#include "driver/gpio.h"
#include "driver/i2c.h"
#include "driver/system.h"
#include "misc.h"

#ifdef K10PRO_PORT
/* The speaker is mono. Keep the tuner's weak-signal soft mute enabled. */
#define BK1080_POWER_ON 0x2201u
#else
#define BK1080_POWER_ON 0x0201u
#endif

static const uint16_t BK1080_RegisterTable[] =
{
    0x0008, 0x1080, BK1080_POWER_ON, 0x0000, 0x40C0, 0x0A1F, 0x002E, 0x02FF,
    0x5B11, 0x0000, 0x411E, 0x0000, 0xCE00, 0x0000, 0x0000, 0x1000,
    0x3197, 0x0000, 0x13FF, 0x9852, 0x0000, 0x0000, 0x0008, 0x0000,
    0x51E1, 0xA8BC, 0x2645, 0x00E4, 0x1CD8, 0x3A50, 0xEAE0, 0x3000,
    0x0200, 0x0000,
};

static bool gIsInitBK1080;

#ifdef K10PRO_PORT
static bool gBK1080Present;
static bool gBK1080Powered;
static bool gBK1080PathSaved;
static bool gBK1080PreviousVhfLna;

static bool BK1080_ReadRegisterRaw(BK1080_Register_t Register, uint16_t *pValue)
{
    uint8_t Value[2];

    I2C_Start();
    if (I2C_Write(0x80) < 0 || I2C_Write((Register << 1) | I2C_READ) < 0) {
        I2C_Stop();
        return false;
    }

    I2C_ReadBuffer(Value, sizeof(Value));
    I2C_Stop();
    *pValue = (Value[0] << 8) | Value[1];
    return true;
}

static bool BK1080_WriteRegisterRaw(BK1080_Register_t Register, uint16_t Value)
{
    uint8_t Buffer[2];

    Buffer[0] = 0x80;
    Buffer[1] = (Register << 1) | I2C_WRITE;
    I2C_Start();
    if (I2C_WriteBuffer(Buffer, sizeof(Buffer)) < 0) {
        I2C_Stop();
        return false;
    }

    Value = ((Value >> 8) & 0xFF) | ((Value & 0xFF) << 8);
    if (I2C_WriteBuffer(&Value, sizeof(Value)) < 0) {
        I2C_Stop();
        return false;
    }

    I2C_Stop();
    return true;
}

static void BK1080_RestoreAudioPath(void)
{
    if (!gBK1080PathSaved)
        return;

    BK4819_ToggleGpioOut(BK4819_GPIO4_PIN32_VHF_LNA, gBK1080PreviousVhfLna);
    gBK1080PathSaved = false;
}

static void BK1080_MarkBusFailure(void)
{
    gBK1080Present      = false;
    gBK1080Powered      = false;
    gIsInitBK1080       = false;
    BK1080_RestoreAudioPath();
}

bool BK1080_K10Active(void)
{
    return gBK1080Present && gBK1080Powered;
}

bool BK1080_K10PowerDown(void)
{
    if (gBK1080Powered &&
        !BK1080_WriteRegisterRaw(BK1080_REG_02_POWER_CONFIGURATION, 0x0241))
        return false;
    gBK1080Powered = false;
    BK1080_RestoreAudioPath();
    return true;
}
#endif

uint16_t BK1080_BaseFrequency;
uint16_t BK1080_FrequencyDeviation;

void BK1080_Init0(void)
{
    BK1080_Init(0,0/*,0*/);
}

void BK1080_Init(uint16_t freq, uint8_t band/*, uint8_t space*/)
{
    unsigned int i;

#ifdef K10PRO_PORT
    if (freq >= 760 && freq <= 1080) {
        if (!gBK1080Powered) {
            /* Stock selects the broadcast branch before probing or waking the tuner. */
            gBK1080PreviousVhfLna = BK4819_IsGpioOutSet(BK4819_GPIO4_PIN32_VHF_LNA);
            gBK1080PathSaved      = true;
            BK4819_ToggleGpioOut(BK4819_GPIO4_PIN32_VHF_LNA, true);
            uint16_t id;
            if (!BK1080_ReadRegisterRaw(BK1080_REG_01_CHIP_ID, &id) || id != 0x1080) {
                BK1080_MarkBusFailure();
                return;
            }
            gBK1080Present = true;
        }

        if (!gIsInitBK1080) {
            for (i = 0; i < ARRAY_SIZE(BK1080_RegisterTable); i++) {
                if (!BK1080_WriteRegisterRaw(i, BK1080_RegisterTable[i])) {
                    BK1080_MarkBusFailure();
                    return;
                }
            }

            SYSTEM_DelayMs(250);

            if (!BK1080_WriteRegisterRaw(BK1080_REG_25_INTERNAL, 0xA83C) ||
                !BK1080_WriteRegisterRaw(BK1080_REG_25_INTERNAL, 0xA8BC)) {
                BK1080_MarkBusFailure();
                return;
            }

            SYSTEM_DelayMs(60);
            gIsInitBK1080 = true;
        }
        else if (!gBK1080Powered && !BK1080_WriteRegisterRaw(BK1080_REG_02_POWER_CONFIGURATION, BK1080_POWER_ON)) {
            BK1080_MarkBusFailure();
            return;
        }

        if (!BK1080_WriteRegisterRaw(BK1080_REG_05_SYSTEM_CONFIGURATION2, 0x0A5F)) {
            BK1080_MarkBusFailure();
            return;
        }

        gBK1080Powered = true;
        BK1080_SetFrequency(freq, band/*, space*/);
        return;
    }

    (void)BK1080_K10PowerDown();
    return;
#endif

    if (freq) {
        // GPIO_ClearBit(&GPIOB->DATA, GPIOB_PIN_BK1080);

        if (!gIsInitBK1080) {
            for (i = 0; i < ARRAY_SIZE(BK1080_RegisterTable); i++)
                BK1080_WriteRegister(i, BK1080_RegisterTable[i]);

            SYSTEM_DelayMs(250);

            BK1080_WriteRegister(BK1080_REG_25_INTERNAL, 0xA83C);
            BK1080_WriteRegister(BK1080_REG_25_INTERNAL, 0xA8BC);

            SYSTEM_DelayMs(60);

            gIsInitBK1080 = true;
        }
        else {
            BK1080_WriteRegister(BK1080_REG_02_POWER_CONFIGURATION, 0x0201);
        }

        #ifdef ENABLE_FEAT_F4HWN
            BK1080_WriteRegister(BK1080_REG_05_SYSTEM_CONFIGURATION2, gMute ? 0x0A10 : 0x0A1F);
        #else
            BK1080_WriteRegister(BK1080_REG_05_SYSTEM_CONFIGURATION2, 0x0A1F);
        #endif
        BK1080_SetFrequency(freq, band/*, space*/);
    }
    else {
        BK1080_WriteRegister(BK1080_REG_02_POWER_CONFIGURATION, 0x0241);
        // GPIO_SetBit(&GPIOB->DATA, GPIOB_PIN_BK1080);
    }
}

uint16_t BK1080_ReadRegister(BK1080_Register_t Register)
{
#ifdef K10PRO_PORT
    uint16_t Value;

    if (!gBK1080Present)
        return 0xFFFF;
    if (!BK1080_ReadRegisterRaw(Register, &Value)) {
        BK1080_MarkBusFailure();
        return 0xFFFF;
    }
    return Value;
#else
    uint8_t Value[2];

    I2C_Start();
    I2C_Write(0x80);
    I2C_Write((Register << 1) | I2C_READ);
    I2C_ReadBuffer(Value, sizeof(Value));
    I2C_Stop();

    return (Value[0] << 8) | Value[1];
#endif
}

void BK1080_WriteRegister(BK1080_Register_t Register, uint16_t Value)
{
#ifdef K10PRO_PORT
    if (!gBK1080Present)
        return;
    if (!BK1080_WriteRegisterRaw(Register, Value))
        BK1080_MarkBusFailure();
#else
    I2C_Start();
    I2C_Write(0x80);
    I2C_Write((Register << 1) | I2C_WRITE);
    Value = ((Value >> 8) & 0xFF) | ((Value & 0xFF) << 8);
    I2C_WriteBuffer(&Value, sizeof(Value));
    I2C_Stop();
#endif
}

void BK1080_Mute(bool Mute)
{
    BK1080_WriteRegister(BK1080_REG_02_POWER_CONFIGURATION, BK1080_POWER_ON | (Mute ? 0x4000u : 0));
}

void BK1080_SetFrequency(uint16_t frequency, uint8_t band/*, uint8_t space*/)
{
#ifdef K10PRO_PORT
    uint16_t channel;

    (void)band;
    if (!gBK1080Present || !gBK1080Powered)
        return;
    if (frequency < 760 || frequency > 1080)
        goto failed;

    /* The stock BK1080 path always uses the 76 MHz channel origin and a
     * 100 kHz tuning grid. 0x0A5F selects its 76-108 MHz configuration. */
    channel = frequency - 760;
    if (!BK1080_WriteRegisterRaw(BK1080_REG_03_CHANNEL, channel))
        goto failed;
    SYSTEM_DelayMs(10);
    if (!BK1080_WriteRegisterRaw(BK1080_REG_03_CHANNEL, channel | 0x8000))
        goto failed;
    for (unsigned retry = 0; retry < 16; ++retry) {
        uint16_t flags;
        if (!BK1080_ReadRegisterRaw(BK1080_REG_10, &flags))
            break;
        if (flags & BK1080_REG_10_STC) {
            uint16_t actual;
            if (BK1080_ReadRegisterRaw(BK1080_REG_11_READ_CHANNEL, &actual) &&
                (actual & BK1080_REG_11_CHANNEL) == channel &&
                BK1080_WriteRegisterRaw(BK1080_REG_03_CHANNEL, channel))
                return;
            break;
        }
        SYSTEM_DelayMs(5);
    }
failed:
    (void)BK1080_WriteRegisterRaw(BK1080_REG_02_POWER_CONFIGURATION, 0x0241);
    BK1080_MarkBusFailure();
#else
    //uint8_t spacings[] = {20,10,5};
    //space %= 3;

    uint16_t channel = (frequency - BK1080_GetFreqLoLimit(band))/* * 10 / spacings[space]*/;

    uint16_t regval = BK1080_ReadRegister(BK1080_REG_05_SYSTEM_CONFIGURATION2);
    regval = (regval & ~(0b11 << 6)) | ((band & 0b11) << 6);
    //regval = (regval & ~(0b11 << 4)) | ((space & 0b11) << 4);

    BK1080_WriteRegister(BK1080_REG_05_SYSTEM_CONFIGURATION2, regval);

    BK1080_WriteRegister(BK1080_REG_03_CHANNEL, channel);
    SYSTEM_DelayMs(10);
    BK1080_WriteRegister(BK1080_REG_03_CHANNEL, channel | 0x8000);
#endif
}

void BK1080_GetFrequencyDeviation(uint16_t Frequency)
{
    BK1080_BaseFrequency      = Frequency;
    BK1080_FrequencyDeviation = BK1080_ReadRegister(BK1080_REG_07) / 16;
}

uint16_t BK1080_GetFreqLoLimit(uint8_t band)
{
#ifdef K10PRO_PORT
    return band ? 860 : 760;
#else
    static const uint16_t lim[] = {875, 760, 760, 640};
    return lim[band % 4];
#endif
}

uint16_t BK1080_GetFreqHiLimit(uint8_t band)
{
#ifdef K10PRO_PORT
    return band ? 1080 : 880;
#else
    static const uint16_t lim[] = {1080, 1080, 900, 760};
    return lim[band % 4];
#endif
}

