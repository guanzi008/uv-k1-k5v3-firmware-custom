/* SPDX-License-Identifier: MIT */
#include "bridge.h"
#include "k10/board.h"
#include "k10/display.h"
#include "k10/hal.h"
#include "k10/keypad.h"
#include "k10/spi_nor.h"

static struct k10_cursor cursor;
static bool nor_ready;
static struct k10_record record;
static enum k10_record_status record_state=K10_RECORD_IO;
static uint8_t jedec[3];
static const char hex[]="0123456789ABCDEF";
static char line[33];

/* Readable in a debugger. No flash write, TX or arbitrary MMIO mailbox.
 * A probe request is consumed once only by a build with RF_PROBE=1.
 * Default builds return false without touching RF pins. */
struct k10_port_diag {
    uint32_t magic, clock_hz, nor_capacity, record_status, slot, vfo;
    uint32_t display_ok, keypad_ok, rf_request, rf_status, rf_raw;
};
volatile struct k10_port_diag k10_port_diag;
const char k10_port_version[] __attribute__((used,section(".firmware_info")))=
    "K10PRO ARMEL P0: diagnostic only";
#define RF_REQUEST 0x4b313052u

static void text(unsigned page,const char *value){k10_ui_text(page,0,value);}
static void hex_text(unsigned page,const char *label,uint32_t value,unsigned digits)
{
    unsigned n=0;
    while(*label && n<24u)line[n++]=*label++;
    for(unsigned i=digits;i>0;--i)line[n++]=hex[(value>>((i-1u)*4u))&15u];
    line[n]=0;text(page,line);
}
static void dec(unsigned page,const char *label,uint32_t value,unsigned digits)
{
    unsigned n=0;
    while(*label && n<24u)line[n++]=*label++;
    for(unsigned i=digits;i>0;--i){line[n+i-1u]=(char)('0'+value%10u);value/=10u;}
    line[n+digits]=0;text(page,line);
}
static void load(void)
{
    record_state=nor_ready?
        (cursor.vfo?k10_read_vfo(cursor.slot/2u,cursor.slot%2u,&record):
                    k10_read_channel(cursor.slot,&record)):K10_RECORD_IO;
    k10_port_diag.record_status=record_state;
    k10_port_diag.slot=cursor.slot;
    k10_port_diag.vfo=cursor.vfo;
}
static void render(void)
{
    k10_ui_clear();
    text(0,"K10PRO / F4HWN PORT P0");
    hex_text(1,"JEDEC: ",((uint32_t)jedec[0]<<16)|((uint32_t)jedec[1]<<8)|jedec[2],6);
    dec(2,cursor.vfo?"VFO SLOT: ":"CHANNEL: ",cursor.slot+1u,3);
    if(record_state==K10_RECORD_OK){
        dec(3,"RX RAW (10HZ): ",record.rx_10hz,10);
        hex_text(4,"ATTR: ",record.attribute,2);
        k10_ascii_name(&record,line);
        text(5,line);
        text(6,k10_mode_name(record.mode));
    }else if(record_state==K10_RECORD_UNUSED)text(3,"UNUSED ATTRIBUTE");
    else text(3,"NOR READ UNAVAILABLE");
    text(7,"NO TX / NO FLASH WRITE");
    k10_port_diag.display_ok=k10_ui_present();
}
int main(void)
{
    k10_port_diag.magic=0x4b313050u;
    k10_port_diag.clock_hz=hal_clock_hz();
    bool screen=display_init();
    if(screen)(void)display_set_backlight(25u,25u,25u);
    k10_port_diag.display_ok=screen;
    nor_ready=spi_nor_init()&&spi_nor_read_jedec(jedec)&&
        spi_nor_capacity_bytes()==K10_NOR_EXPECTED_CAPACITY_BYTES;
    k10_port_diag.nor_capacity=spi_nor_capacity_bytes();
    bool keys=keypad_init();
    k10_port_diag.keypad_ok=keys;
    load();if(screen)render();
    for(;;){
        struct keypad_state s;
        if(keys && keypad_poll(hal_millis(),&s) && (s.events&KEYPAD_PRESS) &&
           k10_navigate(&cursor,s.key)){
            load();if(screen)render();
        }
        if(k10_port_diag.rf_request==RF_REQUEST){
            k10_port_diag.rf_request=0;
            uint16_t value=0;
            k10_port_diag.rf_status=1;
            if(k10_rf_probe(0x67u,&value)){
                k10_port_diag.rf_raw=value;
                k10_port_diag.rf_status=2; /* bus transaction, not detected chip */
            }else k10_port_diag.rf_status=3;
        }
        /* Native PTT is only sampled; never passed to a TX dispatcher. */
        hal_delay_ms(10u);
    }
}
