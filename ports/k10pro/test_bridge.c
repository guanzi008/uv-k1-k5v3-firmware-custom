/* SPDX-License-Identifier: MIT */
#include "bridge.h"
#include "font.h"
#include "k10/spi_nor.h"
#include "k10/display.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static unsigned calls,fail_at;
static uint32_t addr[2];
static size_t size[2];
static uint8_t attr=0xa2,raw[64],presented[1024];
bool spi_nor_read(uint32_t a,void *b,size_t n)
{
    assert(calls<2);addr[calls]=a;size[calls]=n;++calls;
    if(calls==fail_at)return false;
    if(n==1)*(uint8_t*)b=attr;else{assert(n==64);memcpy(b,raw,n);}
    return true;
}
bool display_present(const uint8_t *b,size_t n)
{assert(n==1024);memcpy(presented,b,n);return true;}
struct bus{bool cs,sck,data,output;unsigned bits,reads,clocks;uint8_t cmd;uint16_t word;};
static void level(void *p,enum k10_rf_pin pin,bool hi)
{
    struct bus *b=p;
    switch(pin){
    case K10_RF_CS:b->cs=hi;break;
    case K10_RF_SDATA:b->data=hi;break;
    case K10_RF_SCK:
        if(!b->cs && hi && !b->sck){
            ++b->clocks;
            if(b->output){b->cmd=(uint8_t)((b->cmd<<1)|b->data);++b->bits;}
        }b->sck=hi;break;
    default:assert(0);
    }
}
static void direction(void *p,bool out){((struct bus*)p)->output=out;}
static bool sample(void *p)
{
    struct bus *b=p;assert(!b->cs&&b->sck&&!b->output&&b->reads<16);
    return ((b->word>>(15u-b->reads++))&1u)!=0;
}
static void delay(void *p){(void)p;}
static void rf(uint8_t reg,uint16_t word)
{
    struct bus b={.cs=true,.sck=true,.data=true,.output=true,.word=word};
    const struct k10_rf_io io={&b,level,direction,sample,delay};
    uint16_t value=0;
    assert(k10_rf_read(&io,reg,&value)&&value==word&&b.cmd==(uint8_t)(reg|0x80u));
    assert(b.clocks==24&&b.bits==8&&b.reads==16&&b.cs&&b.sck&&b.output&&b.data);
    assert(!k10_rf_read(&io,0x80,&value)&&b.clocks==24);
}
int main(void)
{
    const unsigned map[]={0,1,2,3,4,5,6,7,8,9,19,19,11,12,14,15,19,10,13,19,19,19,19,19,19,19};
    for(unsigned i=0;i<256;++i)
        assert((unsigned)k10_legacy_key((uint8_t)i)==(i<26?map[i]:19));
    k10_ui_clear();k10_ui_text(0,0,"A");k10_ui_text(7,124,"Z");
    k10_ui_text(8,0,"X");k10_ui_text(0,125,"X");
    k10_ui_text(2,0,"\xff");
    assert(k10_ui_present());
    assert(!memcmp(presented,gFont3x5['A'-32],3)&&presented[3]==0);
    assert(!memcmp(presented+7*128+124,gFont3x5['Z'-32],3)&&presented[1023]==0);
    assert(!memcmp(presented+2*128,gFont3x5['?'-32],3));
    struct k10_record rec={0};
    raw[0]=0x78;raw[1]=0x56;raw[2]=0x34;raw[3]=0x12;
    raw[4]=0x60;raw[5]=0xea;raw[0x15]=3;raw[63]=0x5a;
    for(unsigned i=0;i<999;++i){
        calls=0;assert(k10_read_channel(i,&rec)==K10_RECORD_OK);
        assert(addr[0]==0x11000+i&&addr[1]==i*64&&size[0]==1&&size[1]==64);
        assert(rec.attribute==0xa2&&rec.band==2&&rec.mode==3&&rec.rx_10hz==0x12345678u);
        assert(rec.offset_10hz==60000u&&!memcmp(rec.raw,raw,64));
    }
    for(unsigned b=0;b<7;++b)for(unsigned s=0;s<2;++s){
        calls=0;attr=(uint8_t)b;
        assert(k10_read_vfo(b,s,&rec)==K10_RECORD_OK);
        assert(addr[0]==0x11000+999+b&&addr[1]==0x10000+b*128+s*64);
    }
    calls=0;assert(k10_read_channel(999,&rec)==K10_RECORD_ARGUMENT);
    assert(k10_read_vfo(7,0,&rec)==K10_RECORD_ARGUMENT);
    assert(k10_read_vfo(0,2,&rec)==K10_RECORD_ARGUMENT);
    assert(k10_read_channel(0,NULL)==K10_RECORD_ARGUMENT&&calls==0);
    attr=0xff;assert(k10_read_channel(0,&rec)==K10_RECORD_UNUSED);
    calls=0;fail_at=2;rec.attribute=0x55;
    assert(k10_read_channel(0,&rec)==K10_RECORD_IO&&rec.attribute==0x55);
    calls=0;fail_at=1;assert(k10_read_channel(0,&rec)==K10_RECORD_IO&&calls==1);
    memcpy(rec.raw+0x18,"AB\x81\x40",5);
    char name[11];k10_ascii_name(&rec,name);assert(!strcmp(name,"AB?@"));
    assert(!strcmp(k10_mode_name(3),"CW")&&!strcmp(k10_mode_name(255),"UNKNOWN"));
    struct k10_cursor cursor={0};
    assert(k10_navigate(&cursor,13)&&cursor.slot==998);
    assert(k10_navigate(&cursor,12)&&cursor.slot==0);
    assert(k10_navigate(&cursor,11)&&cursor.vfo&&cursor.slot==0);
    assert(k10_navigate(&cursor,10)&&cursor.slot==1);
    for(unsigned i=0;i<7;++i)assert(k10_navigate(&cursor,16));
    assert(cursor.slot==1&&!k10_navigate(&cursor,21));
    rf(0x67,0xa55a);rf(0,0);rf(0x7f,0xffff);
    assert(!k10_rf_probe(0x67,NULL));uint16_t val=0x1234;
    assert(!k10_rf_probe(0x67,&val)&&val==0x1234);
    puts("K10 port: 256 key values, upstream font/frame, 999 channels, 14 VFOs, RF read vectors and error cases passed");
    return 0;
}
