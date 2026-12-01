/* SPDX-License-Identifier: Apache-2.0 */
#include "af_spectro.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
void frontpanel_draw_text(uint8_t *f,unsigned p,const char *s,bool inv)
{(void)f;(void)s;(void)inv;assert(p<8);}
static int16_t pcm[AF_SPEC_INPUT];
static void tones(unsigned a,unsigned b,int amp)
{
    for(unsigned i=0;i<AF_SPEC_INPUT;++i)
        pcm[i]=(int16_t)(1000+amp*sin(6.283185307179586*a*i/8000.0)
                           +(b?amp*sin(6.283185307179586*b*i/8000.0):0));
}
int main(void)
{
    struct af_spectro s;af_spectro_reset(&s);
    for(unsigned hz=125;hz<=3750;hz+=125){
        tones(hz,0,12000);af_spectro_feed(&s,pcm);
        assert(abs((int)s.first_hz-(int)hz)<=32);
        assert(!s.second_hz);
    }
    tones(1200,2200,9000);af_spectro_feed(&s,pcm);
    assert((abs((int)s.first_hz-1200)<=32&&abs((int)s.second_hz-2200)<=32)||
           (abs((int)s.first_hz-2200)<=32&&abs((int)s.second_hz-1200)<=32));
    uint8_t peak[64];memcpy(peak,s.peak,64);
    for(unsigned i=0;i<480;++i)pcm[i]=1234;
    for(unsigned n=0;n<43;++n)af_spectro_feed(&s,pcm);
    assert(!s.first_hz&&!s.second_hz&&s.rows==40&&s.head<40);
    assert(!memcmp(peak,s.peak,64));
    for(unsigned range=40;range<=80;range+=20){
        s.range=(uint8_t)range;
        for(unsigned sono=0;sono<2;++sono){
            uint8_t fb[1026];memset(fb,0,sizeof fb);fb[0]=0x55;fb[1025]=0xaa;
            af_spectro_draw(&s,fb+1,sono,true);
            assert(fb[0]==0x55&&fb[1025]==0xaa);
        }
    }
    tones(1000,0,30000);af_spectro_reset(&s);af_spectro_feed(&s,pcm);assert(s.first_hz==1000);
    puts("AF Spectro: 30 single tones, dual tones, silence, peak hold, 40-row ring and display bounds passed");
    return 0;
}
