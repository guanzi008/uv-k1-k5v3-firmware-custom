/* Copyright 2026 Armel F4HWN, Apache-2.0: AF Spectro concept, quarter-wave
 * fixed-point FFT and scroll/peak display approach, App/apps/afspectro/afspectro_app.c.
 * New V7 adaptation: nominal 8kHz, three 128-point Hann FFTs, fixed stage
 * scaling, bounded digital-level history. No old board ABI or RF writes.
 * SPDX-License-Identifier: Apache-2.0
 */
#include "af_spectro.h"
#include "k10/frontpanel.h"
#include "decimal.h"
#include <string.h>

#define N 128u
_Static_assert(AF_SPEC_INPUT==480u && AF_SPEC_BINS==N/2u, "PCM layout");
static const int16_t sin_q14[33]={
0,804,1606,2404,3196,3981,4756,5520,6270,7005,7723,8423,9102,9760,10394,11003,11585,12140,12665,13160,13623,14053,14449,14811,15137,15426,15679,15893,16069,16207,16305,16364,16384
};
static int32_t sn(unsigned k)
{
    k &=127u;
    int32_t sign=1;
    if(k>=64u){k-=64u;sign=-1;}
    if(k>32u)k=64u-k;
    return sign*sin_q14[k];
}
static void fft(int16_t re[N],int16_t im[N])
{
    for(unsigned i=1,j=0;i<N;++i){
        unsigned b=N>>1;
        while(j&b){j^=b;b>>=1;}
        j|=b;
        if(i<j){int16_t t=re[i];re[i]=re[j];re[j]=t;}
    }
    /* One factor 1/2 per stage: no data-dependent scaling, all frames
     * use the same reference. Q14 products fit signed 32 bits. */
    for(unsigned half=1,step=N/2;half<N;half*=2,step/=2){
        for(unsigned i=0;i<N;i+=2u*half)for(unsigned j=0;j<half;++j){
            unsigned a=i+j,b=a+half;
            int32_t wr=sn(j*step+32u),wi=-sn(j*step);
            int32_t tr=(wr*re[b]-wi*im[b])/16384;
            int32_t ti=(wr*im[b]+wi*re[b])/16384;
            int32_t ar=re[a],ai=im[a];
            re[a]=(int16_t)((ar+tr)/2);im[a]=(int16_t)((ai+ti)/2);
            re[b]=(int16_t)((ar-tr)/2);im[b]=(int16_t)((ai-ti)/2);
        }
    }
}
static void block_power(const int16_t *pcm,uint32_t powers[AF_SPEC_BINS])
{
    int16_t re[N],im[N];
    int32_t sum=0;
    for(unsigned n=0;n<N;++n)sum+=pcm[n];
    int32_t dc=sum/(int32_t)N;
    for(unsigned n=0;n<N;++n){
        int32_t w=(16384-sn(n+32u))/2;
        re[n]=(int16_t)(((int32_t)pcm[n]-dc)*w/32768);
        im[n]=0;
    }
    fft(re,im);
    for(unsigned k=1;k<AF_SPEC_BINS;++k){
        uint32_t p=(uint32_t)((int32_t)re[k]*re[k])+(uint32_t)((int32_t)im[k]*im[k]);
        powers[k]+=p/3u;
    }
}
/* 10 log10(power), tenths of dB. Zero handled before shifting. */
static unsigned db10(uint32_t power)
{
    static const uint8_t frac[16]={
0,3,5,7,10,12,14,16,18,19,21,23,24,26,27,29
    };
    unsigned e=0;
    for(uint32_t v=power;v>1;v>>=1)++e;
    unsigned m=e>=4?power>>(e-4):power<<(4-e);
    return e*30u+e*103u/1000u+frac[m-16u];
}
static uint8_t attenuation(uint32_t power)
{
    if(!power)return 90u;
    int32_t a=722-(int32_t)db10(power); /* 2^24 digital power reference */
    if(a<=0)return 0;
    unsigned v=(unsigned)(a+5)/10u;
    return (uint8_t)(v>90u?90u:v);
}
void af_spectro_reset(struct af_spectro *s)
{
    memset(s,0,sizeof *s);
    memset(s->level,90,sizeof s->level);
    memset(s->peak,90,sizeof s->peak);
    s->range=60u;
}
void af_spectro_feed(struct af_spectro *s,const int16_t pcm[AF_SPEC_INPUT])
{
    uint32_t power[AF_SPEC_BINS]={0};
    /* Leave the initial 96 samples for the native DC estimator to settle;
     * three consecutive windows cover the remaining 384 samples. */
    for(unsigned i=0;i<3u;++i)block_power(pcm+96u+i*N,power);
    unsigned first=1u,second=0u;
    for(unsigned k=1;k<AF_SPEC_BINS;++k)if(power[k]>power[first])first=k;
    for(unsigned k=1;k<AF_SPEC_BINS;++k){
        if(k+3u>first&&k<first+3u)continue;
        if(!second||power[k]>power[second])second=k;
    }
    for(unsigned k=0;k<AF_SPEC_BINS;++k){
        uint8_t a=attenuation(power[k]);
        s->level[k]=a;
        if(a<s->peak[k])s->peak[k]=a;
    }
    /* Strongest spectral bins, not demodulation or a protocol detector. */
    s->first_hz=power[first]>=64u?(uint16_t)((first*125u+1u)/2u):0u;
    s->second_hz=s->first_hz&&second&&power[second]>=64u&&
        s->level[second]<=s->level[first]+18u?(uint16_t)((second*125u+1u)/2u):0u;
    uint8_t *row=s->history[s->head];
    for(unsigned k=0;k<AF_SPEC_BINS;k+=2u)
        row[k/2u]=(uint8_t)((s->level[k]/6u)|((s->level[k+1u]/6u)<<4));
    s->head=(uint8_t)((s->head+1u)%AF_SPEC_ROWS);
    if(s->rows<AF_SPEC_ROWS)++s->rows;
    s->valid=true;
}
static void dot(uint8_t *fb,unsigned x,unsigned y)
{
    if(x<128u&&y<64u)fb[(y>>3)*128u+x]|=(uint8_t)(1u<<(y&7u));
}
static unsigned height(unsigned a,unsigned range,unsigned pixels)
{
    return a>=range?0u:(range-a)*pixels/range;
}
static void waterfall(const struct af_spectro *s,uint8_t *fb,unsigned y,unsigned rows)
{
    if(rows>s->rows)rows=s->rows;
    for(unsigned age=0;age<rows;++age){
        const uint8_t *row=s->history[(s->head+AF_SPEC_ROWS-1u-age)%AF_SPEC_ROWS];
        for(unsigned k=0;k<AF_SPEC_BINS;++k){
            unsigned a=((row[k/2u]>>((k&1u)*4u))&15u)*6u;
            unsigned v=height(a,s->range,4u);
            if(v>=3u){dot(fb,2u*k,y+age);dot(fb,2u*k+1u,y+age);}
            else if(v==2u)dot(fb,2u*k+((age+k)&1u),y+age);
            else if(v==1u && ((age+k)&1u)==0u)dot(fb,2u*k,y+age);
        }
    }
}
void af_spectro_draw(const struct af_spectro *s,uint8_t *fb,bool sono,bool hold)
{
    char line[22],*out;
    frontpanel_draw_text(fb,0,sono?(hold?"AF SONO       HOLD":"AF SONO          8K"):
                                  (hold?"AF SPECTRO    HOLD":"AF SPECTRO       8K"),true);
    if(s->valid){
        if(sono)waterfall(s,fb,8,40);
        else{
            for(unsigned k=0;k<AF_SPEC_BINS;++k){
                unsigned h=height(s->level[k],s->range,21u);
                unsigned peak=height(s->peak[k],s->range,21u);
                for(unsigned n=0;n<h;++n){dot(fb,2u*k,31u-n);dot(fb,2u*k+1u,31u-n);}
                if(peak)dot(fb,2u*k,32u-peak);
            }
            waterfall(s,fb,33,15);
        }
    }else frontpanel_draw_text(fb,2,"WAIT AUDIO",false);
    memcpy(line,"PK ",3);out=line+3;
    if(s->first_hz)out=format_number(out,s->first_hz,4);
    else {memcpy(out,"----",4);out+=4;}
    *out++='/';
    if(s->second_hz)out=format_number(out,s->second_hz,4);
    else {memcpy(out,"----",4);out+=4;}
    memcpy(out,"Hz ",3);out+=3;out=format_number(out,s->range,2);memcpy(out,"dB",3);
    frontpanel_draw_text(fb,6,line,false);
    frontpanel_draw_text(fb,7,"0  1  2  3  4k MENU",false);
}
