/* Copyright 2025 muzkr
 * https://github.com/muzkr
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

#include <string.h>

#include "driver/py25q16.h"
#include "driver/gpio.h"
#include "py32f071_ll_bus.h"
#include "py32f071_ll_system.h"
#include "py32f071_ll_spi.h"
#include "py32f071_ll_dma.h"
#include "driver/system.h"
#include "driver/systick.h"
#include "external/printf/printf.h"
#include "misc.h"

/* MBMARK was an on-screen SPI trace used while bringing up multiboot (M1/M2).
 * The tracer is gone; keep the call sites as no-ops. */
#define MBMARK(s)

// #define DEBUG

#define SPIx SPI2
#define CHANNEL_RD LL_DMA_CHANNEL_4
#define CHANNEL_WR LL_DMA_CHANNEL_5

#define CS_PIN GPIO_MAKE_PIN(GPIOA, LL_GPIO_PIN_3)

#define SECTOR_SIZE 0x1000
#define PAGE_SIZE 0x100

#ifndef K10PRO_PORT
static uint32_t SectorCacheAddr = 0x1000000;
#endif
#if !defined(K10PRO_PORT) || defined(ENABLE_FEAT_F4HWN_OVERLAY_APPS)
#if defined(ENABLE_FEAT_F4HWN_MULTIBOOT_OVERLAY) || defined(K10PRO_PORT)
/* Fixed-address SRAM for App code and the legacy restore stub. */
static uint8_t SectorCache[SECTOR_SIZE]
    __attribute__((section(".bss.mb_workspace"), aligned(4), used));
#else
static uint8_t SectorCache[SECTOR_SIZE];
#endif
#endif
static uint8_t BlackHole[4] __attribute__((aligned(4)));
static volatile bool TC_Flag;

/* Compiler barrier around each DMA transfer. The DMA reads or writes the
 * buffer behind the compiler's back, and the TC_Flag wait is only a volatile
 * load: it does not order plain memory accesses. Without a barrier, cross-file
 * optimisation (LTO) may leave stores to the buffer pending after the DMA has
 * started, or reuse buffer values read before the transfer ended. Emits no
 * instruction. */
#define DMA_BARRIER() __COMPILER_BARRIER()

#ifdef ENABLE_FEAT_F4HWN_MULTIBOOT
/* Active settings-bank base (see py25q16.h). 0 = bank 0 / historical
 * config region, i.e. an identity mapping. */
static uint32_t BankBase = 0;

void PY25Q16_SetBankBase(uint32_t Base)
{
    BankBase = Base;
}

/* Redirect config-region accesses (addr < boundary) into the active bank.
 * Calibration/logo/slots/marker (addr >= boundary) are returned unchanged.
 * BankBase is sector-aligned, so alignment done by callers is preserved. */
static inline uint32_t BankMap(uint32_t Address)
{
    return (Address < PY25Q16_BANK_SHARED_FROM) ? (Address + BankBase) : Address;
}
#else
static inline uint32_t BankMap(uint32_t Address)
{
    return Address;
}
#endif

static inline void CS_Assert()
{
    GPIO_ResetOutputPin(CS_PIN);
}

static inline void CS_Release()
{
    GPIO_SetOutputPin(CS_PIN);
}

static void SPI_Init()
{
    LL_APB1_GRP1_EnableClock(LL_APB1_GRP1_PERIPH_SPI2);
    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_DMA1);
    LL_IOP_GRP1_EnableClock(LL_IOP_GRP1_PERIPH_GPIOA);

    do
    {
        // SCK: PA0
        // MOSI: PA1
        // MISO: PA2

        LL_GPIO_InitTypeDef InitStruct;
        LL_GPIO_StructInit(&InitStruct);
        InitStruct.Mode = LL_GPIO_MODE_ALTERNATE;
        InitStruct.Speed = LL_GPIO_SPEED_FREQ_VERY_HIGH;
        InitStruct.OutputType = LL_GPIO_OUTPUT_PUSHPULL;
        InitStruct.Pull = LL_GPIO_PULL_UP;

        InitStruct.Pin = LL_GPIO_PIN_0;
        InitStruct.Alternate = LL_GPIO_AF8_SPI2;
        LL_GPIO_Init(GPIOA, &InitStruct);

        InitStruct.Pin = LL_GPIO_PIN_1 | LL_GPIO_PIN_2;
        InitStruct.Alternate = LL_GPIO_AF9_SPI2;
        LL_GPIO_Init(GPIOA, &InitStruct);

    } while (0);

    LL_SYSCFG_SetDMARemap(DMA1, CHANNEL_RD, LL_SYSCFG_DMA_MAP_SPI2_RD);
    LL_SYSCFG_SetDMARemap(DMA1, CHANNEL_WR, LL_SYSCFG_DMA_MAP_SPI2_WR);

    NVIC_SetPriority(DMA1_Channel4_5_6_7_IRQn, 1);
    NVIC_EnableIRQ(DMA1_Channel4_5_6_7_IRQn);

    LL_SPI_InitTypeDef InitStruct;
    LL_SPI_StructInit(&InitStruct);
    InitStruct.Mode = LL_SPI_MODE_MASTER;
    InitStruct.TransferDirection = LL_SPI_FULL_DUPLEX;
    InitStruct.ClockPhase = LL_SPI_PHASE_2EDGE;
    InitStruct.ClockPolarity = LL_SPI_POLARITY_HIGH;
    InitStruct.BaudRate = LL_SPI_BAUDRATEPRESCALER_DIV2;
    InitStruct.BitOrder = LL_SPI_MSB_FIRST;
    InitStruct.NSS = LL_SPI_NSS_SOFT;
    InitStruct.CRCCalculation = LL_SPI_CRCCALCULATION_DISABLE;
    LL_SPI_Init(SPIx, &InitStruct);

    LL_SPI_Enable(SPIx);
}

static void SPI_ReadBuf(uint8_t *Buf, uint32_t Size)
{
    LL_SPI_Disable(SPIx);
    LL_DMA_DisableChannel(DMA1, CHANNEL_RD);
    LL_DMA_DisableChannel(DMA1, CHANNEL_WR);

    LL_DMA_ClearFlag_GI4(DMA1);

    LL_DMA_ConfigTransfer(DMA1, CHANNEL_RD,                 //
                          LL_DMA_DIRECTION_PERIPH_TO_MEMORY //
                              | LL_DMA_MODE_NORMAL          //
                              | LL_DMA_PERIPH_NOINCREMENT   //
                              | LL_DMA_MEMORY_INCREMENT     //
                              | LL_DMA_PDATAALIGN_BYTE      //
                              | LL_DMA_MDATAALIGN_BYTE      //
                              | LL_DMA_PRIORITY_MEDIUM      //
    );

    LL_DMA_ConfigTransfer(DMA1, CHANNEL_WR,                 //
                          LL_DMA_DIRECTION_MEMORY_TO_PERIPH //
                              | LL_DMA_MODE_NORMAL          //
                              | LL_DMA_PERIPH_NOINCREMENT   //
                              | LL_DMA_MEMORY_NOINCREMENT   //
                              | LL_DMA_PDATAALIGN_BYTE      //
                              | LL_DMA_MDATAALIGN_BYTE      //
                              | LL_DMA_PRIORITY_MEDIUM      //
    );

    LL_DMA_SetMemoryAddress(DMA1, CHANNEL_RD, (uint32_t)Buf);
    LL_DMA_SetPeriphAddress(DMA1, CHANNEL_RD, LL_SPI_DMA_GetRegAddr(SPIx));
    LL_DMA_SetDataLength(DMA1, CHANNEL_RD, Size);

    LL_DMA_SetMemoryAddress(DMA1, CHANNEL_WR, (uint32_t)BlackHole);
    LL_DMA_SetPeriphAddress(DMA1, CHANNEL_WR, LL_SPI_DMA_GetRegAddr(SPIx));
    LL_DMA_SetDataLength(DMA1, CHANNEL_WR, Size);

    DMA_BARRIER();      // earlier CPU stores to Buf land before the DMA overwrites it
    TC_Flag = false;
    LL_DMA_EnableIT_TC(DMA1, CHANNEL_RD);
    LL_DMA_EnableChannel(DMA1, CHANNEL_RD);
    LL_DMA_EnableChannel(DMA1, CHANNEL_WR);

    LL_SPI_EnableDMAReq_RX(SPIx);
    LL_SPI_Enable(SPIx);
    LL_SPI_EnableDMAReq_TX(SPIx);

    while (!TC_Flag)
        ;
    DMA_BARRIER();      // Buf now holds the DMA data: read it from memory
}

#ifndef K10PRO_PORT
static void SPI_WriteBuf(const uint8_t *Buf, uint32_t Size)
{
    LL_SPI_Disable(SPIx);
    LL_DMA_DisableChannel(DMA1, CHANNEL_RD);
    LL_DMA_DisableChannel(DMA1, CHANNEL_WR);

    LL_DMA_ClearFlag_GI4(DMA1);

    LL_DMA_ConfigTransfer(DMA1, CHANNEL_RD,                 //
                          LL_DMA_DIRECTION_PERIPH_TO_MEMORY //
                              | LL_DMA_MODE_NORMAL          //
                              | LL_DMA_PERIPH_NOINCREMENT   //
                              | LL_DMA_MEMORY_NOINCREMENT   //
                              | LL_DMA_PDATAALIGN_BYTE      //
                              | LL_DMA_MDATAALIGN_BYTE      //
                              | LL_DMA_PRIORITY_LOW         //
    );

    LL_DMA_ConfigTransfer(DMA1, CHANNEL_WR,                 //
                          LL_DMA_DIRECTION_MEMORY_TO_PERIPH //
                              | LL_DMA_MODE_NORMAL          //
                              | LL_DMA_PERIPH_NOINCREMENT   //
                              | LL_DMA_MEMORY_INCREMENT     //
                              | LL_DMA_PDATAALIGN_BYTE      //
                              | LL_DMA_MDATAALIGN_BYTE      //
                              | LL_DMA_PRIORITY_LOW         //
    );

    LL_DMA_SetMemoryAddress(DMA1, CHANNEL_RD, (uint32_t)BlackHole);
    LL_DMA_SetPeriphAddress(DMA1, CHANNEL_RD, LL_SPI_DMA_GetRegAddr(SPIx));
    LL_DMA_SetDataLength(DMA1, CHANNEL_RD, Size);

    LL_DMA_SetMemoryAddress(DMA1, CHANNEL_WR, (uint32_t)Buf);
    LL_DMA_SetPeriphAddress(DMA1, CHANNEL_WR, LL_SPI_DMA_GetRegAddr(SPIx));
    LL_DMA_SetDataLength(DMA1, CHANNEL_WR, Size);

    DMA_BARRIER();      // Buf is complete in memory before the DMA reads it
    TC_Flag = false;
    LL_DMA_EnableIT_TC(DMA1, CHANNEL_RD);
    LL_DMA_EnableChannel(DMA1, CHANNEL_RD);
    LL_DMA_EnableChannel(DMA1, CHANNEL_WR);

    LL_SPI_EnableDMAReq_RX(SPIx);
    LL_SPI_Enable(SPIx);
    LL_SPI_EnableDMAReq_TX(SPIx);

    while (!TC_Flag)
        ;
    DMA_BARRIER();      // the caller may change Buf once the DMA has read it
}
#endif

static uint8_t SPI_WriteByte(uint8_t Value)
{
    while (!LL_SPI_IsActiveFlag_TXE(SPIx))
        ;
    LL_SPI_TransmitData8(SPIx, Value);
    while (!LL_SPI_IsActiveFlag_RXNE(SPIx))
        ;
    return LL_SPI_ReceiveData8(SPIx);
}

static void WriteAddr(uint32_t Addr);
static uint8_t ReadStatusReg(uint32_t Which);
static void WaitWIP();
#ifndef K10PRO_PORT
static void WriteEnable();
static void SectorErase(uint32_t Addr, uint8_t Cmd);
static void SectorProgram(uint32_t Addr, const uint8_t *Buf, uint32_t Size, uint8_t Cmd);
static void PageProgram(uint32_t Addr, const uint8_t *Buf, uint32_t Size, uint8_t Cmd);
#endif
static void ReadBufferRaw(uint32_t Address, void *pBuffer, uint32_t Size, uint8_t Cmd);

// Main-array opcodes. The same functions send the security-register ones
// (PY25Q16_SEC_*), which take the same address and data phases.
#define CMD_READ    0x03
#ifndef K10PRO_PORT
#define CMD_PROGRAM 0x02
#define CMD_ERASE   0x20      // 4 KiB sector
#endif

void PY25Q16_Init()
{
    CS_Release();
    SPI_Init();
}

static void ReadBufferRaw(uint32_t Address, void *pBuffer, uint32_t Size, uint8_t Cmd)
{
    MBMARK("RD cmd");          // about to assert CS + send read command
    CS_Assert();

    SPI_WriteByte(Cmd);        // Send read command
    MBMARK("RD addr");         // command sent, about to send address
    WriteAddr(Address);        // Send address (3 bytes)
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
    if (Cmd == PY25Q16_SEC_READ)
        SPI_WriteByte(0xff);   // the security read has a dummy byte
#endif

    MBMARK("RD flush");        // address sent, about to flush RX FIFO
    // CRITICAL: Flush RX FIFO before DMA to remove residual data
    while (LL_SPI_RX_FIFO_EMPTY != LL_SPI_GetRxFIFOLevel(SPIx))
    {
        LL_SPI_ReceiveData8(SPIx);  // Read and discard
    }

    MBMARK("RD data");         // FIFO flushed, about to read the data
    if (Size >= 16) {
        SPI_ReadBuf((uint8_t *)pBuffer, Size);
    } else {
        for (uint32_t i = 0; i < Size; i++)
        {
            ((uint8_t *)(pBuffer))[i] = SPI_WriteByte(0xff);
        }
    }

    MBMARK("RD end");          // data read, about to release CS
    CS_Release();
}

void PY25Q16_ReadBuffer(uint32_t Address, void *pBuffer, uint32_t Size)
{
    ReadBufferRaw(BankMap(Address), pBuffer, Size, CMD_READ);
}

#if defined(ENABLE_FEAT_F4HWN_EXT_FLASH_RW) || defined(ENABLE_FEAT_F4HWN_MULTIBOOT)
// Raw physical read bypassing the active config-bank mapping (BankMap).
void PY25Q16_ReadBufferPhysical(uint32_t Address, void *pBuffer, uint32_t Size)
{
    WaitWIP();
    ReadBufferRaw(Address, pBuffer, Size, CMD_READ);
}
#endif

#if defined(ENABLE_FEAT_F4HWN_EXT_FLASH_RW) || defined(ENABLE_AIRCOPY_FLASH)
// Raw physical erase/program backing the host dump/restore UART commands.
// Every mutation drops the sector cache so the normal logical write path can
// never trust stale data afterwards.
void PY25Q16_SectorErasePhysical(uint32_t Address)
{
#ifdef K10PRO_PORT
    (void)Address;
#else
    SectorErase(Address, CMD_ERASE);      // caller supplies a 4 KiB-aligned address
    PY25Q16_InvalidateCache();
#endif
}

void PY25Q16_WriteBufferPhysical(uint32_t Address, const void *pBuffer, uint32_t Size)
{
#ifdef K10PRO_PORT
    (void)Address;
    (void)pBuffer;
    (void)Size;
#else
    // Program across page boundaries; the caller must have erased the sector(s).
    SectorProgram(Address, (const uint8_t *)pBuffer, Size, CMD_PROGRAM);
    PY25Q16_InvalidateCache();
#endif
}
#endif

// Like PY25Q16_ReadBuffer, but waits for the flash to be idle first (WIP=0),
// exactly as PY25Q16_WriteBuffer does before its internal reads. A standalone
// read issued while the chip is still busy from a prior program/erase never
// returns the expected data.
void PY25Q16_ReadBufferSafe(uint32_t Address, void *pBuffer, uint32_t Size)
{
    MBMARK("SAFE wip");        // about to WaitWIP()
    WaitWIP();
    MBMARK("SAFE rb");         // WaitWIP done, about to ReadBuffer
    PY25Q16_ReadBuffer(Address, pBuffer, Size);
}

void PY25Q16_WriteBuffer(uint32_t Address, const void *pBuffer, uint32_t Size, bool Append)
{
#ifdef K10PRO_PORT
    /* This API receives legacy F4HWN addresses. K10 channel writes use the
     * separately bounded transaction and its dedicated NOR commands. */
    (void)Address;
    (void)pBuffer;
    (void)Size;
    (void)Append;
    return;
#else
    Address = BankMap(Address);   /* map once; internal reads use *Raw below */

#ifdef DEBUG
    printf("spi flash write: %06x %ld %d\n", Address, Size, Append);
#endif

    //#ifdef ENABLE_FEAT_F4HWN_DEBUG
    //    gDebug++;
    //#endif

    uint32_t SecIndex = Address / SECTOR_SIZE;
    uint32_t SecAddr = SecIndex * SECTOR_SIZE;
    uint32_t SecOffset = Address % SECTOR_SIZE;
    uint32_t SecSize = SECTOR_SIZE - SecOffset;

    while (Size)
    {
        // CRITICAL FIX #1: Wait for flash ready before processing each sector
        WaitWIP();

        if (Size < SecSize)
        {
            SecSize = Size;
        }

        if (SecAddr != SectorCacheAddr)
        {
            /* SecAddr is already in mapped space (Address was mapped above), so
             * read raw to avoid mapping a second time. */
            ReadBufferRaw(SecAddr, SectorCache, SECTOR_SIZE, CMD_READ);
            SectorCacheAddr = SecAddr;
        }

        if (0 != memcmp(pBuffer, (char *)SectorCache + SecOffset, SecSize))
        {
            bool Erase = false;
            const uint8_t *oldData = SectorCache + SecOffset;
            const uint8_t *newData = (const uint8_t *)pBuffer;

            for (uint32_t i = 0; i < SecSize; i++)
            {
                // NOR flash programming can only change bits from 1 to 0.
                if ((oldData[i] & newData[i]) != newData[i])
                {
                    Erase = true;
                    break;
                }
            }

            memcpy(SectorCache + SecOffset, pBuffer, SecSize);

            if (Erase)
            {
                SectorErase(SecAddr, CMD_ERASE);

                // CRITICAL FIX #2: Erase takes ~300ms, must complete before program starts
                WaitWIP();

                if (Append)
                {
                    SectorProgram(SecAddr, SectorCache, SecOffset + SecSize, CMD_PROGRAM);
                    memset(SectorCache + SecOffset + SecSize, 0xff, SECTOR_SIZE - SecOffset - SecSize);
                }
                else
                {
                    SectorProgram(SecAddr, SectorCache, SECTOR_SIZE, CMD_PROGRAM);
                }
            }
            else
            {
                SectorProgram(Address, pBuffer, SecSize, CMD_PROGRAM);
            }
        }

        Address += SecSize;
        pBuffer += SecSize;
        Size -= SecSize;

        SecAddr += SECTOR_SIZE;
        SecOffset = 0;
        SecSize = SECTOR_SIZE;
    } // while

    // CRITICAL FIX #3: Ensure all writes complete before function returns
    WaitWIP();
#endif
}

void PY25Q16_SectorErase(uint32_t Address)
{
#ifdef K10PRO_PORT
    (void)Address;
    return;
#else
    Address = BankMap(Address);
    Address -= (Address % SECTOR_SIZE);
    SectorErase(Address, CMD_ERASE);
    if (SectorCacheAddr == Address)
    {
        memset(SectorCache, 0xff, SECTOR_SIZE);
    }
#endif
}

void PY25Q16_InvalidateCache(void)
{
#ifndef K10PRO_PORT
    /* Same "no sector cached" sentinel as the initial value: the next write
     * re-reads its sector from flash instead of trusting SectorCache. */
    SectorCacheAddr = 0x1000000;
#endif
}

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
#ifdef K10PRO_PORT
#include "k10_app_storage.h"
#endif
/* Expose the 4 KiB sector cache as the overlay-app workspace. It lives in
 * .bss.mb_workspace (the overlay VMA), so an app blob linked there runs in
 * place once copied in. The caller InvalidateCache()s around its use. */
uint8_t *PY25Q16_OverlayBuffer(void)
{
    return SectorCache;
}

/* Erase the sector at Address and program the workspace back as its content:
 * for the loader, which read that sector into the workspace and patched it
 * there. One erase, where patching through PY25Q16_WriteBuffer costs one per
 * call and cannot take its data from the workspace it reloads. */
void PY25Q16_OverlayWriteSector(uint32_t Address)
{
#ifdef K10PRO_PORT
    (void)K10_APP_SaveHeader(Address, SectorCache);
#else
    Address = BankMap(Address);
    WaitWIP();
    SectorErase(Address, CMD_ERASE);
    WaitWIP();
    SectorProgram(Address, SectorCache, SECTOR_SIZE, CMD_PROGRAM);
    WaitWIP();
    PY25Q16_InvalidateCache();
#endif
}

/* Security registers: the main-array erase, page program (split at 256-byte
 * pages, inside which a program wraps) and read, with their opcodes. They work
 * in place, without the sector cache, so they are safe while an overlay app
 * runs from it. The OTP lock bits, which a Write Status Register would set,
 * are never written. */
void PY25Q16_Security(uint8_t Cmd, uint32_t Address, void *pBuffer, uint32_t Size)
{
#ifdef K10PRO_PORT
    (void)Cmd;
    (void)Address;
    (void)pBuffer;
    (void)Size;
    return;
#else
    WaitWIP();
    if (Cmd == PY25Q16_SEC_ERASE)
        SectorErase(Address, Cmd);
    else if (Cmd == PY25Q16_SEC_PROGRAM)
        SectorProgram(Address, (const uint8_t *)pBuffer, Size, Cmd);
    else
        ReadBufferRaw(Address, pBuffer, Size, Cmd);
#endif
}

bool PY25Q16_SecurityLocked(uint8_t Register)
{
    // The status register reads fine even while a program or erase runs.
    return (ReadStatusReg(1) >> (Register + 2u)) & 1u;   // LB1..LB3 = S11..S13
}
#endif

static inline void WriteAddr(uint32_t Addr)
{
    SPI_WriteByte(0xff & (Addr >> 16));
    SPI_WriteByte(0xff & (Addr >> 8));
    SPI_WriteByte(0xff & Addr);
}

static uint8_t ReadStatusReg(uint32_t Which)
{
    uint8_t Cmd;
    switch (Which)
    {
    case 0:
        Cmd = 0x5;
        break;
    case 1:
        Cmd = 0x35;
        break;
    case 2:
        Cmd = 0x15;
        break;
    default:
        return 0;
    }

    CS_Assert();
    SPI_WriteByte(Cmd);
    uint8_t Value = SPI_WriteByte(0xff);
    CS_Release();

    return Value;
}

static void WaitWIP()
{
    for (int i = 0; i < 1000000; i++)
    {
        uint8_t Status = ReadStatusReg(0);
        if (1 & Status) // WIP
        {
            SYSTICK_DelayUs(10);
            continue;
        }
        break;
    }
}

#ifdef K10PRO_PORT
#include "k10_memory.h"
#include "k10_nor_layout.h"
static bool writable_nor;

uint32_t PY25Q16_K10JedecId(void)
{
    CS_Assert();
    SPI_WriteByte(0x9f);
    const uint8_t manufacturer = SPI_WriteByte(0xff);
    const uint8_t family = SPI_WriteByte(0xff);
    const uint8_t capacity = SPI_WriteByte(0xff);
    CS_Release();
    return (uint32_t)manufacturer << 16 | (uint32_t)family << 8 | capacity;
}

bool PY25Q16_K10DetectWritableNor(void)
{
    const uint32_t id = PY25Q16_K10JedecId();
    const uint8_t manufacturer = id >> 16, family = id >> 8, capacity = id;
    /* The archived K10 Pro reports 68 40 16 (Boya 4 MiB). */
    writable_nor = capacity == 0x16 && ((manufacturer == 0x85 && family == 0x60) ||
                   ((manufacturer == 0x68 || manufacturer == 0xc8) && family == 0x40) ||
                   (manufacturer == 0xef && (family == 0x40 || family == 0x70)));
    return writable_nor;
}

static bool k10_write_area(uint32_t sector)
{
    return K10_MEMORY_TargetSector(sector) ||
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
           (sector >= K10_NOR_APP_DIRECTORY && sector < K10_NOR_APP_END) ||
#endif
           (sector >= K10_NOR_JOURNAL_OWNER && sector < K10_NOR_JOURNAL_END);
}

static bool k10_wait_ready(void)
{
    for (unsigned i = 0; i < 2000; ++i) {
        const uint8_t status = ReadStatusReg(0);
        if (status == 0xff)
            return false;
        if (!(status & 1u))
            return true;
        SYSTEM_DelayMs(1);
    }
    return false;
}

static bool k10_modify(uint8_t command, uint32_t address, const uint8_t *data, unsigned count)
{
    if (!writable_nor || !k10_wait_ready())
        return false;
    CS_Assert();
    SPI_WriteByte(6);
    CS_Release();
    uint8_t status = ReadStatusReg(0);
    if (status == 0xff || (status & 3u) != 2u)
        return false;
    CS_Assert();
    SPI_WriteByte(command);
    WriteAddr(address);
    for (unsigned i = 0; i < count; ++i)
        SPI_WriteByte(data[i]);
    CS_Release();
    return k10_wait_ready();
}

bool PY25Q16_K10EraseSector(uint32_t sector)
{
    return !(sector & (SECTOR_SIZE - 1u)) && k10_write_area(sector) && sector != K10_NOR_JOURNAL_OWNER &&
           k10_modify(0x20, sector, NULL, 0);
}

bool PY25Q16_K10ProgramPage(uint32_t address, const uint8_t *data, uint16_t length)
{
    const uint32_t sector = address & ~(SECTOR_SIZE - 1u);
    return k10_write_area(sector) && data && length && length <= PAGE_SIZE - address % PAGE_SIZE &&
           (sector != K10_NOR_JOURNAL_OWNER || (address == sector && length == 16u) ||
            (address == K10_NOR_JOURNAL_MIGRATED && length == 1u && *data == 0)) &&
           k10_modify(0x02, address, data, length);
}

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
#include "board.h"
enum { K10_ERASE_BLOCK = 0x10000u };
_Static_assert(!(K10_NOR_ORIGINAL_END % K10_ERASE_BLOCK) &&
               !(K10_NOR_APP_END % K10_ERASE_BLOCK) &&
               !(K10_NOR_SIZE % K10_ERASE_BLOCK),
               "K10 first boot erase boundaries must be block-aligned");

static bool private_init_failed;

bool PY25Q16_K10PrivateInitFailed(void)
{
    return private_init_failed;
}

static bool k10_marker_matches(uint32_t address, const uint8_t signature[16])
{
    uint8_t stored[16];
    PY25Q16_ReadBuffer(address, stored, sizeof(stored));
    return memcmp(stored, signature, sizeof(stored)) == 0;
}

static bool k10_blank_region(uint32_t address, uint32_t size)
{
    /* Startup runs before any app uses this DMA buffer as its workspace. */
    for (uint32_t offset = 0; offset < size; offset += SECTOR_SIZE) {
        PY25Q16_ReadBuffer(address + offset, SectorCache, sizeof(SectorCache));
        for (unsigned i = 0; i < sizeof(SectorCache); ++i)
            if (SectorCache[i] != UINT8_MAX)
                return false;
    }
    return true;
}

void PY25Q16_K10InitializePrivate(void (*show_progress)(void))
{
    static const uint8_t ready[16] = "K10F4-UPPER-1";
    static const uint8_t apps[16] = K10_NOR_APP_SIGNATURE;
    static const uint8_t journal[16] = K10_NOR_JOURNAL_SIGNATURE;
    private_init_failed = true;
    if (!k10_wait_ready() || !PY25Q16_K10DetectWritableNor())
        return;
    if (!k10_marker_matches(K10_NOR_PRIVATE_MARKER, ready)) {
        show_progress();
        /* An upgrade can already have our Apps and a live CPS transaction.
         * Keep those ranges intact so their usual recovery can run next. */
        uint32_t address = k10_marker_matches(K10_NOR_APP_DIRECTORY, apps) ?
                           K10_NOR_APP_END : K10_NOR_ORIGINAL_END;
        const bool keep_journal = k10_marker_matches(K10_NOR_JOURNAL_OWNER, journal);
        while (address < K10_NOR_SIZE) {
            if (BOARD_PowerSenseResetPending())
                return;
            if (keep_journal && address == K10_NOR_JOURNAL_OWNER) {
                address = K10_NOR_JOURNAL_END;
                continue;
            }
            /* Both protected ranges begin on block boundaries. Only sectors
             * next to a retained journal require 4 KiB erases. */
            const bool block = !(address % K10_ERASE_BLOCK);
            const uint32_t length = block ? K10_ERASE_BLOCK : SECTOR_SIZE;
            if (!k10_blank_region(address, length) &&
                (!k10_modify(block ? 0xd8 : 0x20, address, NULL, 0) ||
                 !k10_blank_region(address, length)))
                return;
            address += length;
        }
        /* Publish only after verifying the erased ranges. An interrupted
         * initialization can continue at boot, skipping clean ranges. */
        if (!k10_modify(0x02, K10_NOR_PRIVATE_MARKER, ready, sizeof(ready)) ||
            !k10_marker_matches(K10_NOR_PRIVATE_MARKER, ready))
            return;
    }
    private_init_failed = false;
}
#endif
#endif

#ifndef K10PRO_PORT
static void WriteEnable()
{
    CS_Assert();
    SPI_WriteByte(0x6);
    CS_Release();
}

static void SectorErase(uint32_t Addr, uint8_t Cmd)
{
#ifdef DEBUG
    printf("spi flash sector erase: %06x\n", Addr);
#endif
    WriteEnable();
    WaitWIP();

    CS_Assert();
    SPI_WriteByte(Cmd);
    WriteAddr(Addr);
    CS_Release();

    WaitWIP();
}

static void SectorProgram(uint32_t Addr, const uint8_t *Buf, uint32_t Size, uint8_t Cmd)
{
    uint32_t Size1 = PAGE_SIZE - (Addr % PAGE_SIZE);

    while (Size)
    {
        if (Size < Size1)
        {
            Size1 = Size;
        }

        PageProgram(Addr, Buf, Size1, Cmd);

        Addr += Size1;
        Buf += Size1;
        Size -= Size1;

        Size1 = PAGE_SIZE;
    }
}

static void PageProgram(uint32_t Addr, const uint8_t *Buf, uint32_t Size, uint8_t Cmd)
{
#ifdef DEBUG
    printf("spi flash page program: %06x %ld\n", Addr, Size);
#endif

    WriteEnable();
    // WaitWIP();

    CS_Assert();

    SPI_WriteByte(Cmd);
    WriteAddr(Addr);

    if (Size >= 16)
    {
        SPI_WriteBuf(Buf, Size);
    }
    else
    {
        for (uint32_t i = 0; i < Size; i++)
        {
            SPI_WriteByte(Buf[i]);
        }
    }

    CS_Release();

    WaitWIP();
}
#endif

void DMA1_Channel4_5_6_7_IRQHandler()
{
    if (LL_DMA_IsActiveFlag_TC4(DMA1) && LL_DMA_IsEnabledIT_TC(DMA1, CHANNEL_RD))
    {
        LL_DMA_DisableIT_TC(DMA1, CHANNEL_RD);
        LL_DMA_ClearFlag_TC4(DMA1);

        // Wait a tiny bit for SPI to finish
        SYSTICK_DelayUs(10);  // ← ADD THIS

        uint32_t timeout = 10000;
        
        while ((LL_SPI_TX_FIFO_EMPTY != LL_SPI_GetTxFIFOLevel(SPIx)) && timeout--)
            ;
        
        timeout = 10000;
        while (LL_SPI_IsActiveFlag_BSY(SPIx) && timeout--)
            ;
        
        timeout = 10000;
        while ((LL_SPI_RX_FIFO_EMPTY != LL_SPI_GetRxFIFOLevel(SPIx)) && timeout--)
            ;

        LL_SPI_DisableDMAReq_TX(SPIx);
        LL_SPI_DisableDMAReq_RX(SPIx);

        TC_Flag = true;
    }
}
