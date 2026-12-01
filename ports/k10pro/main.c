/* SPDX-License-Identifier: MIT */
#include "bridge.h"
#include "rf_contract.h"
#include "cw_core.h"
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
    uint32_t rssi_raw, noise_raw, glitch_raw;
    uint32_t cw_threshold, cw_dot_ms, cw_status, cw_dropped, cw_length;
    char cw_text[K10_CW_TEXT_CAP+1u];
};
volatile struct k10_port_diag k10_port_diag;
const char k10_port_version[] __attribute__((used,section(".firmware_info")))=
    "K10PRO ARMEL P1: diagnostic only";
#define RF_REQUEST 0x4b313052u
#define METRIC_REQUEST 0x4b31304du
#define CW_START 0x4b313043u
#define CW_STOP 0x4b313058u
static struct k10_cw cw;
static bool cw_active;
static uint32_t last_cw_poll,last_cw_draw;
static void publish_cw(void)
{
    k10_port_diag.cw_length=cw.length;
    k10_port_diag.cw_dropped=cw.dropped;
    for(unsigned i=0;i<=cw.length;++i)k10_port_diag.cw_text[i]=cw.text[i];
}
static bool snapshot(void)
{
    struct k10_rf_metrics m;
    if(!k10_rf_read_metrics(&m))return false;
    k10_port_diag.rssi_raw=m.rssi;
    k10_port_diag.noise_raw=m.noise;
    k10_port_diag.glitch_raw=m.glitch;
    return true;
}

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
static void render_cw(void)
{
    k10_ui_clear();
    text(0,"CW RAW / NO AUTO TUNE");
    dec(1,"RSSI COUNT: ",k10_port_diag.rssi_raw,3);
    dec(2,"DOT MS: ",cw.dot_ms,3);
    unsigned start=0u;
    for(unsigned page=3;page<=5;++page){
        unsigned n=0;
        while(start<cw.length&&n<32u)line[n++]=cw.text[start++];
        line[n]=0;text(page,line);
    }
    text(6,"MANUAL THRESHOLD / RX");
    text(7,"EXIT STOPS / NO RF WRITE");
    k10_port_diag.display_ok=k10_ui_present();
}
static void render(void)
{
    k10_ui_clear();
    text(0,"K10PRO / F4HWN PORT P1");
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
    k10_port_diag.magic=0x4b313051u;
    k10_port_diag.cw_dot_ms=80u;
    k10_port_diag.cw_threshold=120u;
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
        if (hal_power_off_pending())
            hal_system_reset();
        struct keypad_state s;
        uint32_t now=hal_millis();
        if(keys && keypad_poll(now,&s) && (s.events&KEYPAD_PRESS)){
            if(cw_active){
                if(s.key==18u){
                    cw_active=false;k10_port_diag.cw_status=3u;
                    if(screen)render();
                }
            }else if(k10_navigate(&cursor,s.key)){
                load();if(screen)render();
            }
        }
        uint32_t request=k10_port_diag.rf_request;
        if(request){
            k10_port_diag.rf_request=0;
            if(request==RF_REQUEST){
                uint16_t value=0;
                k10_port_diag.rf_status=1;
                if(k10_rf_probe(0x67u,&value)){
                    k10_port_diag.rf_raw=value;k10_port_diag.rf_status=2;
                }else k10_port_diag.rf_status=3;
            }else if(request==METRIC_REQUEST){
                k10_port_diag.rf_status=snapshot()?2u:3u;
            }else if(request==CW_START){
                uint32_t dot=k10_port_diag.cw_dot_ms,threshold=k10_port_diag.cw_threshold;
                cw_active=false;
                if(dot<=300u && threshold<=511u &&
                   k10_cw_init(&cw,(uint16_t)dot,(uint16_t)threshold,now) && snapshot()){
                    cw_active=true;k10_port_diag.cw_status=1u;
                    last_cw_poll=last_cw_draw=hal_millis();
                    publish_cw();
                    if(screen)render_cw();
                }else {k10_port_diag.cw_status=2u;if(screen)render();}
            }else if(request==CW_STOP){
                cw_active=false;k10_port_diag.cw_status=3u;
                if(screen)render();
            }else k10_port_diag.rf_status=3u;
        }
        now=hal_millis();
        if(cw_active&&(uint32_t)(now-last_cw_poll)>=10u){
            last_cw_poll=now;
            uint16_t raw;
            if(k10_rf_probe(0x67u,&raw)){
                k10_port_diag.rssi_raw=raw&0x1ffu;
                k10_cw_sample(&cw,(uint16_t)k10_port_diag.rssi_raw,now);
                publish_cw();
                if(screen&&(uint32_t)(now-last_cw_draw)>=250u){
                    last_cw_draw=now;render_cw();
                }
            }else{
                cw_active=false;k10_port_diag.cw_status=2u;
                if(screen)render();
            }
        }
        /* No PTT dispatch, no RF register writes, no automatic tuning. */
        hal_delay_ms(cw_active?1u:10u);
    }
}
