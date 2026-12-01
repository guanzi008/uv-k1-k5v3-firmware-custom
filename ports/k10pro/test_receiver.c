/* SPDX-License-Identifier: MIT */
#include "rf_contract.h"
#include "cw_core.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static unsigned reads,fail_at;
bool k10_rf_probe(uint8_t reg,uint16_t *out){
    static const uint8_t order[]={0x67,0x65,0x63};
    assert(reads<3 && reg==order[reads]);++reads;
    if(reads==fail_at)return false;
    *out=0xa55a;return true;
}
static uint32_t now;
static void level(struct k10_cw *d,bool on,unsigned ms){
    assert(ms%10==0);
    for(unsigned i=0;i<ms;i+=10){
        now+=10;k10_cw_sample(d,on?200u:20u,now);
    }
}
static void symbol(struct k10_cw *d,const char *s,unsigned dot){
    for(;*s;++s){level(d,true,*s=='-'?dot*3:dot);level(d,false,dot);}
    level(d,false,2*dot);
}
static void message(unsigned dot,uint32_t start){
    struct k10_cw d;
    now=start;assert(k10_cw_init(&d,(uint16_t)dot,100,now));
    level(&d,false,1000);
    symbol(&d,"...",dot);symbol(&d,"---",dot);symbol(&d,"...",dot);
    level(&d,false,4*dot);
    symbol(&d,"-.-.",dot);symbol(&d,"--.-",dot);
    level(&d,false,4*dot);
    if(strcmp(d.text,"SOS CQ"))fprintf(stderr,"dot %u got <%s>\n",dot,d.text);
    assert(!strcmp(d.text,"SOS CQ") && d.dropped==0);
}
int main(void){
    struct k10_rf_metrics m;
    for(unsigned v=0;v<=65535;++v){
        k10_rf_decode_metrics((uint16_t)v,(uint16_t)v,(uint16_t)v,&m);
        assert(m.rssi==(v&511u)&&m.noise==(v&127u)&&m.glitch==(v&255u));
    }
    assert(k10_rf_read_metrics(&m)&&reads==3&&m.rssi==0x15a&&m.noise==0x5a&&m.glitch==0x5a);
    reads=0;fail_at=2;m.rssi=42;
    assert(!k10_rf_read_metrics(&m)&&reads==2&&m.rssi==42);
    struct k10_rf_reg pair[2];k10_rf_split_word(0x12345678u,pair);
    assert(pair[0].reg==0x38&&pair[0].value==0x5678&&pair[1].reg==0x39&&pair[1].value==0x1234);
    assert(k10_stock_init[0].reg==0&&k10_stock_init[0].value==0x8000);
    assert(k10_stock_init[48].reg==0x33&&k10_stock_init[48].value==0x8000);
    assert(k10_stock_three_write[2].reg==0x30&&k10_stock_three_write[2].value==0xc1fe);
    message(50,0);message(80,0);message(120,0);message(80,0xffffff00u);
    struct k10_cw d;now=0;assert(k10_cw_init(&d,80,100,now));
    level(&d,false,400);level(&d,true,10);level(&d,false,500);assert(!d.length);
    level(&d,true,1600);level(&d,false,600);assert(!strcmp(d.text,"?"));
    assert(k10_cw_init(&d,80,100,now));
    level(&d,false,400);level(&d,true,60);now+=100;k10_cw_sample(&d,20,now);
    assert(d.dropped==1&&d.length==1&&d.text[0]=='?');
    assert(!k10_cw_init(&d,0,100,now)&&!k10_cw_init(&d,80,512,now));
    assert(k10_cw_init(&d,80,100,now));
    level(&d,false,400);
    for(unsigned i=0;i<110;++i)symbol(&d,".",80);
    assert(d.length==96&&d.text[96]==0&&d.text[0]=='E');
    puts("K10 receiver: 65536 raw metric vectors, stock plans, CW messages at 3 speeds/wrap, spikes, gaps and buffer bounds passed");
    return 0;
}
