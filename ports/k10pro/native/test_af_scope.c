/* SPDX-License-Identifier: Apache-2.0 */
#include "af_scope.h"
#include "k10/frontpanel.h"
#include "decimal.h"
#include "channel_display.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint8_t fb[1026];
char *format_frequency(char *text,uint32_t hz){char *o=format_decimal(text,hz/1000000u);*o++='.';return format_number(o,hz%1000000u/10u,5);}
void frontpanel_draw_text(uint8_t *f,unsigned p,const char *s,bool inv)
{(void)f;(void)s;(void)inv;assert(p<8);}
static void tone(struct af_scope *s,unsigned hz,int bias)
{
    int16_t data[96];
    s->count=0;
    for(unsigned b=0;b<5;++b){
        for(unsigned i=0;i<96;++i)data[i]=(int16_t)(bias+12000*sin(6.283185307179586*hz*(96*b+i)/8000.0));
        assert(af_scope_push(s,data,96)==(b==4));
    }
    af_scope_analyze(s);
}
int main(void)
{
    struct af_scope s;
    af_scope_reset(&s);assert(s.spp==2&&!s.ready);
    for(unsigned h=100;h<=2400;h+=100){
        tone(&s,h,800);
        /* Linear interpolation becomes less accurate near Nyquist. */
        assert(s.hz && abs((int)s.hz-(int)h)<=h/40+3);
        assert(s.pp>20000&&s.ready);
    }
    for(unsigned sp=1;sp<=3;++sp)for(unsigned edge=0;edge<2;++edge){
        s.spp=(uint8_t)sp;s.falling=edge;
        tone(&s,650,0);
        for(unsigned x=0;x<128;++x)assert(s.low[x]>=-14&&s.high[x]<=14&&s.low[x]<=s.high[x]);
        memset(fb,0,sizeof fb);fb[0]=0x55;fb[1025]=0xaa;
        af_scope_draw(&s,fb+1,145525000);
        assert(fb[0]==0x55&&fb[1025]==0xaa);
    }
    af_scope_reset(&s);
    int16_t dc[96];for(unsigned i=0;i<96;++i)dc[i]=1234;
    for(unsigned b=0;b<5;++b)assert(af_scope_push(&s,dc,96)==(b==4));
    af_scope_analyze(&s);assert(!s.hz&&!s.pp);
    assert(!af_scope_push(&s,dc,1));
    puts("AF scope: 24 tone frequencies, 3 timebases, both edges, DC and framebuffer guards passed");
    return 0;
}
