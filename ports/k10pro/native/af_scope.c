/* Derived from the carrier-audio measurement and trigger in
 * App/apps/afscope/afscope_app.c, Copyright 2026 Armel F4HWN
 * https://github.com/armel, Apache-2.0.
 * Modified for the UV-K10 Pro v7 8 kHz DMA PCM and native page framebuffer.
 * SPDX-License-Identifier: Apache-2.0
 */
#include "af_scope.h"
#include "k10/frontpanel.h"
#include "channel_display.h"
#include "decimal.h"
#include <string.h>

void af_scope_reset(struct af_scope *s)
{
    memset(s,0,sizeof *s);
    s->spp=2;
    af_spectro_reset(&s->spectro);
    s->dirty=true;
}
struct periods {int32_t first,last; unsigned count,outliers;};
static struct periods crossings(const struct af_scope *s,int32_t dc,int32_t h,int32_t mean)
{
    struct periods p={0,-1,0,0};
    bool armed=false;
    int32_t prev=(int32_t)s->samples[0]-dc;
    for(unsigned n=1;n<AF_SCOPE_SAMPLES;++n){
        int32_t v=(int32_t)s->samples[n]-dc;
        if(v < -h)armed=true;
        else if(armed&&prev<0&&v>=0){
            int32_t t=(int32_t)((n-1u)*256u)+(-prev*256)/(v-prev);
            armed=false;
            if(!p.count)p.first=t;
            if(p.count&&mean){
                int32_t dt=t-p.last, e=mean/8;
                if(dt>mean+e||dt<mean-e)++p.outliers;
            }
            p.last=t;++p.count;
        }
        prev=v;
    }
    return p;
}
static int8_t scale(int32_t v,int32_t amp)
{
    int32_t y=v*14/amp;
    if(y>14)y=14;
    if(y< -14)y=-14;
    return (int8_t)y;
}
void af_scope_analyze(struct af_scope *s)
{
    if(!s||s->count!=AF_SCOPE_SAMPLES||s->spp<1||s->spp>3)return;
    int32_t mn=s->samples[0],mx=mn,sum=0;
    for(unsigned i=0;i<AF_SCOPE_SAMPLES;++i){
        int32_t v=s->samples[i];sum+=v;
        if(v<mn)mn=v;
        if(v>mx)mx=v;
    }
    int32_t dc=sum/(int32_t)AF_SCOPE_SAMPLES,pp=mx-mn,h=pp/8;
    if(h<32)h=32;
    s->pp=(uint16_t)pp;s->hz=0;
    struct periods p=crossings(s,dc,h,0);
    if(pp>=256&&p.count>=3){
        int32_t mean=(p.last-p.first+(int32_t)(p.count-1u)/2)/(int32_t)(p.count-1u);
        if(mean>0){
            struct periods spread=crossings(s,dc,h,mean);
            uint32_t freq=(AF_SCOPE_RATE*256u+(uint32_t)mean/2u)/(uint32_t)mean;
            if(spread.outliers*8u<spread.count&&freq>=100u&&freq<=3000u)
                s->hz=(uint16_t)freq;
        }
    }
    unsigned start=0,limit=AF_SCOPE_SAMPLES-AF_SCOPE_WIDTH*s->spp;
    bool armed=false;
    int32_t sg=s->falling?-1:1,prev=((int32_t)s->samples[0]-dc)*sg;
    for(unsigned n=1;n<=limit;++n){
        int32_t v=((int32_t)s->samples[n]-dc)*sg;
        if(v< -h)armed=true;
        else if(armed&&prev<0&&v>=0){start=n;break;}
        prev=v;
    }
    int32_t amp=mx-dc;
    if(dc-mn>amp)amp=dc-mn;
    if(amp<128)amp=128;
    for(unsigned x=0;x<AF_SCOPE_WIDTH;++x){
        unsigned i=start+x*s->spp;
        int32_t lo=s->samples[i]-dc,hi=lo;
        for(unsigned k=1;k<s->spp;++k){
            int32_t v=s->samples[i+k]-dc;
            if(v<lo)lo=v;
            if(v>hi)hi=v;
        }
        s->low[x]=scale(lo,amp);s->high[x]=scale(hi,amp);
    }
    s->ready=s->dirty=true;
}
bool af_scope_push(struct af_scope *s,const int16_t *pcm,unsigned n)
{
    if(!s||!pcm||s->count>AF_SCOPE_SAMPLES||n>AF_SCOPE_SAMPLES-s->count)return false;
    for(unsigned i=0;i<n;++i)s->samples[s->count++]=pcm[i];
    return s->count==AF_SCOPE_SAMPLES; /* Analyze only after DMA is stopped. */
}
void af_scope_finish(struct af_scope *s)
{
    af_scope_analyze(s);
    if(s->view && s->count==AF_SCOPE_SAMPLES && !s->spec_fed){
        af_spectro_feed(&s->spectro,s->samples);
        s->spec_fed=true;
    }
}
void af_scope_view(struct af_scope *s)
{
    s->view=(uint8_t)((s->view+1u)%3u);
    if(s->count==AF_SCOPE_SAMPLES)af_scope_finish(s);
    s->dirty=true;
}
static void pixel(uint8_t *fb,unsigned x,unsigned y)
{
    if(x<128u&&y<64u)fb[(y>>3)*128u+x]|=(uint8_t)(1u<<(y&7u));
}
static void column(uint8_t *fb,unsigned x,int a,int b)
{
    int t=a<b?a:b, end=a>b?a:b;
    for(int y=t;y<=end;++y)pixel(fb,x,(unsigned)y);
}
void af_scope_draw(const struct af_scope *s,uint8_t *fb,uint32_t hz)
{
    if(s->view){af_spectro_draw(&s->spectro,fb,s->view==2u,s->hold);return;}
    char line[24],*out;
    frontpanel_draw_text(fb,0,s->hold?"AF SCOPE       HOLD":"AF SCOPE       8K",true);
    if(!s->ready)frontpanel_draw_text(fb,2,"WAIT AUDIO",false);
    else {
        for(unsigned x=0;x<128u;++x){
            if(x%4u==0)pixel(fb,x,24);
            if(x%32u==0)for(unsigned y=10;y<=38;y+=4)pixel(fb,x,y);
            int a=24-s->low[x],b=24-s->high[x];
            column(fb,x,a,b);
            if(x)column(fb,x,24-s->high[x-1u],b);
        }
        out=line;
        if(s->hz)out=format_number(out,s->hz,4);
        else {memcpy(out,"----",4);out+=4;}
        memcpy(out,"Hz PP ",6);out+=6;format_number(out,s->pp,5);
        frontpanel_draw_text(fb,5,line,false);
    }
    out=format_frequency(line,hz);*out++=' ';
    out=format_number(out,s->spp*4u,2);
    memcpy(out,"ms/d",5);
    frontpanel_draw_text(fb,6,line,false);
    frontpanel_draw_text(fb,7,"UP/DN *HOLD MENU",false);
}
