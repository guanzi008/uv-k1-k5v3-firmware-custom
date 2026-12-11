/* SPDX-License-Identifier: Apache-2.0 */
#include "k10_app_storage.h"

#include <stddef.h>
#include <string.h>

#include "apps/app_overlay.h"
#include "driver/py25q16.h"
#include "k10_nor_layout.h"

enum {
    APP_OWNER = K10_NOR_APP_DIRECTORY,
    APP_TRANSACTION = APP_OWNER + K10_NOR_SECTOR,
    APP_STAGE = K10_NOR_APP_STAGE,
    SLOT_SIZE = K10_NOR_APP_SLOT_SIZE,
    SECTOR_SIZE = K10_NOR_SECTOR,
    PAGE_SIZE = K10_NOR_PAGE,
    STAGE_MAGIC = 0x3150414bu,

    LIST = 0x0780,
    BEGIN = 0x0782,
    WRITE = 0x0784,
    COMMIT = 0x0786,
    REMOVE = 0x0788,
    READ = 0x078a,
};

static const uint8_t owner_signature[16] = K10_NOR_APP_SIGNATURE;
static struct {
    uint32_t session;
    uint16_t next;
    uint8_t slot;
    bool active;
} transfer;

struct transaction {
    uint32_t magic, slot, image_crc, header_crc;
    uint8_t committed, done;
};

static uint32_t crc_update(uint32_t crc, const uint8_t *data, unsigned size)
{
    while (size--) {
        crc ^= *data++;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0);
    }
    return crc;
}

static uint32_t crc_region(uint32_t address, unsigned size)
{
    uint8_t page[PAGE_SIZE];
    uint32_t crc = UINT32_MAX;
    while (size) {
        const unsigned count = size > sizeof(page) ? sizeof(page) : size;
        PY25Q16_ReadBuffer(address, page, count);
        crc = crc_update(crc, page, count);
        address += count;
        size -= count;
    }
    return ~crc;
}

static bool blank(uint32_t address, unsigned size)
{
    uint8_t page[PAGE_SIZE];
    while (size) {
        const unsigned count = size > sizeof(page) ? sizeof(page) : size;
        PY25Q16_ReadBuffer(address, page, count);
        for (unsigned i = 0; i < count; ++i)
            if (page[i] != UINT8_MAX)
                return false;
        address += count;
        size -= count;
    }
    return true;
}

static bool erase(uint32_t address)
{
    return blank(address, SECTOR_SIZE) ||
           (PY25Q16_K10EraseSector(address) && blank(address, SECTOR_SIZE));
}

static bool program(uint32_t address, const uint8_t *data, unsigned size)
{
    uint8_t verify[PAGE_SIZE];
    if (!PY25Q16_K10ProgramPage(address, data, size))
        return false;
    PY25Q16_ReadBuffer(address, verify, size);
    return !memcmp(verify, data, size);
}

static bool copy_pages(uint32_t to, uint32_t from, unsigned count)
{
    uint8_t page[PAGE_SIZE];
    for (unsigned offset = 0; offset < count; offset += PAGE_SIZE) {
        PY25Q16_ReadBuffer(from + offset, page, sizeof(page));
        bool erased = true;
        for (unsigned i = 0; i < sizeof(page); ++i)
            erased &= page[i] == UINT8_MAX;
        if (!erased && !program(to + offset, page, sizeof(page)))
            return false;
    }
    return true;
}

static bool finish_transaction(void)
{
    struct transaction saved;
    PY25Q16_ReadBuffer(APP_TRANSACTION, &saved, sizeof(saved));
    if (saved.committed != 0 || saved.done == 0)
        return true;
    if (saved.magic != STAGE_MAGIC || saved.slot >= K10_NOR_APP_SLOT_COUNT ||
        saved.header_crc != ~crc_update(UINT32_MAX, (const uint8_t *)&saved, offsetof(struct transaction, header_crc)))
        return false;
    const uint32_t address = APP_SLOT_BASE(saved.slot);
    if (crc_region(address, SLOT_SIZE) != saved.image_crc) {
        if (crc_region(APP_STAGE, SLOT_SIZE) != saved.image_crc ||
            !erase(address) || !erase(address + SECTOR_SIZE) ||
            !copy_pages(address + PAGE_SIZE, APP_STAGE + PAGE_SIZE, SLOT_SIZE - PAGE_SIZE) ||
            !copy_pages(address, APP_STAGE, PAGE_SIZE) || crc_region(address, SLOT_SIZE) != saved.image_crc)
            return false;
    }
    const uint8_t zero = 0;
    if (!program(APP_TRANSACTION + offsetof(struct transaction, done), &zero, 1))
        return false;
    APP_NotifySlotChanged();
    return true;
}

bool K10_APP_Recover(void)
{
    if (PY25Q16_K10PrivateInitFailed())
        return false;
    uint8_t owner[sizeof(owner_signature)];
    PY25Q16_ReadBuffer(APP_OWNER, owner, sizeof(owner));
    if (memcmp(owner, owner_signature, sizeof(owner)))
        return blank(APP_OWNER, sizeof(owner));
    return PY25Q16_K10DetectWritableNor() && finish_transaction();
}

void K10_APP_Cancel(void)
{
    transfer.active = false;
}

static bool acquire(void)
{
    uint8_t owner[sizeof(owner_signature)];
    if (PY25Q16_K10PrivateInitFailed() || !PY25Q16_K10DetectWritableNor())
        return false;
    PY25Q16_ReadBuffer(APP_OWNER, owner, sizeof(owner));
    if (!memcmp(owner, owner_signature, sizeof(owner)))
        return finish_transaction();
    return blank(APP_OWNER, K10_NOR_APP_END - APP_OWNER) &&
           program(APP_OWNER, owner_signature, sizeof(owner_signature));
}

static bool reset_stage(void)
{
    return erase(APP_TRANSACTION) && erase(APP_STAGE) && erase(APP_STAGE + SECTOR_SIZE);
}

static bool publish(uint8_t slot)
{
    struct transaction next = {.magic = STAGE_MAGIC, .slot = slot,
                               .image_crc = crc_region(APP_STAGE, SLOT_SIZE)};
    next.header_crc = ~crc_update(UINT32_MAX, (const uint8_t *)&next, offsetof(struct transaction, header_crc));
    const uint8_t zero = 0;
    return program(APP_TRANSACTION, (const uint8_t *)&next, offsetof(struct transaction, committed)) &&
           program(APP_TRANSACTION + offsetof(struct transaction, committed), &zero, 1) &&
           finish_transaction();
}

static uint8_t check_image(uint8_t slot)
{
    app_header_t staged, installed;
    PY25Q16_ReadBuffer(APP_STAGE, &staged, sizeof(staged));
    if (staged.link_vma != (uint32_t)PY25Q16_OverlayBuffer())
        return APP_ERR_VMA;
    const uint8_t status = APP_CheckHeader(&staged);
    if (status != APP_OK)
        return status;
    if (crc_region(APP_STAGE + APP_CODE_OFFSET, staged.code_size) != staged.code_crc32 ||
        (staged.asset_size && (uint16_t)crc_region(APP_STAGE + APP_ASSET_OFFSET, staged.asset_size) != staged.asset_crc))
        return APP_ERR_CRC;
    if (APP_SlotInfo(slot, &installed) == APP_OK && memcmp(staged.name, installed.name, APP_NAME_LEN))
        return APP_ERR_AUTH;
    return APP_OK;
}

bool K10_APP_SaveHeader(uint32_t address, const uint8_t *sector)
{
    if (address < K10_NOR_APP_BASE || address >= K10_NOR_APP_END ||
        (address - K10_NOR_APP_BASE) % SLOT_SIZE || transfer.active || !acquire() || !reset_stage())
        return false;
    const unsigned slot = (address - K10_NOR_APP_BASE) / SLOT_SIZE;
    for (unsigned offset = 0; offset < SECTOR_SIZE; offset += PAGE_SIZE)
        if (!program(APP_STAGE + offset, sector + offset, PAGE_SIZE))
            return false;
    return copy_pages(APP_STAGE + SECTOR_SIZE, address + SECTOR_SIZE, SECTOR_SIZE) &&
           check_image(slot) == APP_OK && publish(slot);
}

static unsigned u16(const uint8_t *data)
{
    return data[0] | (unsigned)data[1] << 8;
}

static void put16(uint8_t *data, unsigned value)
{
    data[0] = value;
    data[1] = value >> 8;
}

static void storage_diagnostic(uint8_t *data)
{
    const uint32_t id = PY25Q16_K10JedecId();
    data[1] = id >> 16;
    data[2] = id >> 8;
    data[3] = id;
    if (data[3] == 0x15u) {
        data[0] = 1; /* 2 MiB, upper-half addresses may alias stock data. */
    } else if (!PY25Q16_K10DetectWritableNor()) {
        data[0] = 2; /* JEDEC did not match a supported writable chip. */
    } else if (PY25Q16_K10PrivateInitFailed()) {
        data[0] = 6; /* Upper-half initialization did not complete. */
    } else {
        uint8_t owner[sizeof(owner_signature)];
        PY25Q16_ReadBuffer(APP_OWNER, owner, sizeof(owner));
        data[0] = !memcmp(owner, owner_signature, sizeof(owner)) ? 4 :
                  blank(APP_OWNER, sizeof(owner)) ? 5 : 3;
    }
}

unsigned K10_APP_Command(uint32_t session, uint8_t *body, unsigned size)
{
    const unsigned command = u16(body), length = u16(body + 2);
    if (command < LIST || command > READ || (command & 1u) || length < 1 || size != length + 4u)
        return 0;
    const uint8_t slot = body[4];
    const uint32_t address = APP_SLOT_BASE(slot);
    unsigned reply = 2;
    uint8_t status = APP_ERR_SIZE;
    if (slot >= K10_NOR_APP_FONT_SLOT) {
        status = APP_ERR_SLOT;
    } else if (command == LIST && length == 1) {
        status = APP_ERR_STORAGE;
        if (K10_APP_Recover()) {
            PY25Q16_ReadBuffer(address, body + 6, sizeof(app_header_t));
            reply += sizeof(app_header_t);
            status = APP_OK;
        }
    } else if (command == BEGIN && length == 1) {
        app_header_t header;
        transfer.active = false;
        status = APP_ERR_STORAGE;
        if (acquire() && (APP_SlotInfo(slot, &header) == APP_OK || blank(address, SLOT_SIZE)) && reset_stage()) {
            transfer.session = session;
            transfer.slot = slot;
            transfer.next = 0;
            transfer.active = true;
            status = APP_OK;
        }
    } else if (command == WRITE && length == 3u + APP_SLOT_READ_MAX && transfer.active &&
               transfer.slot == slot && transfer.session == session) {
        const unsigned offset = u16(body + 5);
        if (offset + APP_SLOT_READ_MAX <= SLOT_SIZE && offset == transfer.next &&
            program(APP_STAGE + offset, body + 7, APP_SLOT_READ_MAX)) {
            transfer.next += APP_SLOT_READ_MAX;
            status = APP_OK;
        }
    } else if (command == COMMIT && length == 1 && transfer.active && transfer.slot == slot &&
               transfer.session == session && transfer.next == SLOT_SIZE) {
        transfer.active = false;
        status = check_image(slot);
        if (status == APP_OK && !publish(slot))
            status = APP_ERR_CRC;
    } else if (command == REMOVE && length == 1) {
        transfer.active = false;
        status = APP_ERR_STORAGE;
        if (acquire() && APP_SlotInfo(slot, NULL) == APP_OK && reset_stage() && publish(slot))
            status = APP_OK;
    } else if (command == READ && length == 3) {
        const unsigned offset = u16(body + 5);
        if (offset + APP_SLOT_READ_MAX <= SLOT_SIZE) {
            status = APP_ERR_STORAGE;
            if (K10_APP_Recover()) {
                PY25Q16_ReadBuffer(address + offset, body + 6, APP_SLOT_READ_MAX);
                reply += APP_SLOT_READ_MAX;
                status = APP_OK;
            }
        }
    }
    if (status == APP_ERR_STORAGE) {
        storage_diagnostic(body + 6);
        reply += 4u;
    }
    put16(body, command + 1u);
    put16(body + 2, reply);
    body[4] = slot;
    body[5] = status;
    return reply + 4u;
}
