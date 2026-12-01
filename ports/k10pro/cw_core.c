/* SPDX-License-Identifier: MIT
 * Independent small timing core inspired by the carrier-envelope approach in
 * App/apps/cwdecode/cwdecode_app.c (Armel F4HWN, Apache-2.0).
 * No overlay assets, legacy RF controls or audio initialization are imported.
 */
#include "cw_core.h"
#include <stddef.h>
static const struct {uint16_t code;char letter;} symbols[]={
    {63u,'0'},
    {47u,'1'},
    {39u,'2'},
    {35u,'3'},
    {33u,'4'},
    {32u,'5'},
    {48u,'6'},
    {56u,'7'},
    {60u,'8'},
    {62u,'9'},
    {5u,'A'},
    {24u,'B'},
    {26u,'C'},
    {12u,'D'},
    {2u,'E'},
    {18u,'F'},
    {14u,'G'},
    {16u,'H'},
    {4u,'I'},
    {23u,'J'},
    {13u,'K'},
    {20u,'L'},
    {7u,'M'},
    {6u,'N'},
    {15u,'O'},
    {22u,'P'},
    {29u,'Q'},
    {10u,'R'},
    {8u,'S'},
    {3u,'T'},
    {9u,'U'},
    {17u,'V'},
    {11u,'W'},
    {25u,'X'},
    {27u,'Y'},
    {28u,'Z'},
    {85u,'.'},
    {115u,','},
    {76u,'?'},
    {50u,'/'},
    {49u,'='},
    {42u,'+'},
    {97u,'-'},
};
static void append(struct k10_cw *d,char c)
{
    if(d->length==K10_CW_TEXT_CAP){
        for(unsigned i=1;i<d->length;++i)d->text[i-1u]=d->text[i];
        --d->length;
    }
    d->text[d->length++]=c;
    d->text[d->length]=0;
    d->have_text=true;
}
static void clear_symbol(struct k10_cw *d){d->code=1;d->depth=0;}
static void finish(struct k10_cw *d)
{
    if(!d->depth)return;
    char c='?';
    if(d->depth<=7u){
        for(unsigned i=0;i<sizeof symbols/sizeof symbols[0];++i){
            if(symbols[i].code==d->code){c=symbols[i].letter;break;}
        }
    }
    append(d,c);clear_symbol(d);
}
static void service_gap(struct k10_cw *d,uint32_t now)
{
    uint32_t gap=now-d->edge;
    if(d->gap==0u && gap>=((uint32_t)d->dot_ms*5u)/2u){
        finish(d);d->gap=1u;
    }
    if(d->gap==1u && gap>=(uint32_t)d->dot_ms*6u)d->gap=2u;
}
static void add_mark(struct k10_cw *d,uint32_t length)
{
    if(length<20u)return;
    if(length>1200u){append(d,'?');clear_symbol(d);return;}
    bool dash=length>(uint32_t)d->dot_ms*2u;
    uint32_t estimate=dash?length/3u:length;
    uint32_t lo=(uint32_t)d->dot_ms*7u/8u,hi=(uint32_t)d->dot_ms*9u/8u;
    if(estimate<lo)estimate=lo;
    if(estimate>hi)estimate=hi;
    estimate=(3u*d->dot_ms+estimate+2u)/4u;
    d->dot_ms=(uint16_t)(estimate<30u?30u:estimate>300u?300u:estimate);
    if(d->depth<7u){
        d->code=(uint16_t)((d->code<<1)|(dash?1u:0u));++d->depth;
    }else d->depth=8u;
}
bool k10_cw_init(struct k10_cw *d,uint16_t dot_ms,uint16_t threshold,uint32_t now)
{
    if(!d||dot_ms<30u||dot_ms>300u||threshold<7u||threshold>511u)return false;
    *d=(struct k10_cw){0};
    d->dot_ms=dot_ms;d->threshold=threshold;
    d->last=d->edge=d->candidate_at=now;
    d->code=1;
    return true;
}
static uint16_t median(uint16_t a,uint16_t b,uint16_t c)
{
    return a>b?(b>c?b:(a>c?c:a)):(a>c?a:(b>c?c:b));
}
void k10_cw_sample(struct k10_cw *d,uint16_t raw,uint32_t now)
{
    if(!d||!d->dot_ms||raw>511u)return;
    uint32_t elapsed=now-d->last;
    if(d->seeded && elapsed<5u)return;
    d->last=now;
    if(!d->seeded||elapsed>50u){
        if(d->seeded){
            ++d->dropped;
            if(d->down||d->depth)append(d,'?');
        }
        d->samples[0]=d->samples[1]=d->samples[2]=raw;
        d->index=0;d->seeded=true;d->down=false;d->candidate=false;
        d->stuck=false;d->gap=0;clear_symbol(d);d->edge=d->candidate_at=now;
    }
    d->samples[d->index]=raw;
    d->index=(uint8_t)((d->index+1u)%3u);
    uint16_t sample=median(d->samples[0],d->samples[1],d->samples[2]);
    bool high=sample>=(d->down||d->stuck?d->threshold-6u:d->threshold);
    if(d->stuck){
        if(!high){d->stuck=false;d->candidate=false;d->edge=now;d->gap=0;}
        return;
    }
    if(d->down && high && now-d->edge>1200u){
        append(d,'?');clear_symbol(d);d->down=false;d->candidate=false;
        d->stuck=true;d->edge=now;d->gap=0;return;
    }
    if(high==d->down){d->candidate=high;d->candidate_at=now;}
    else if(high!=d->candidate){d->candidate=high;d->candidate_at=now;}
    else if(now-d->candidate_at>=10u){
        uint32_t at=d->candidate_at;
        if(high){
            service_gap(d,at);
            if(d->gap==2u&&d->have_text&&d->length&&d->text[d->length-1u]!=' ')
                append(d,' ');
        }else{
            add_mark(d,at-d->edge);d->gap=0;
        }
        d->down=high;d->edge=at;d->candidate_at=now;
    }
    if(!d->down&&!d->candidate)service_gap(d,now);
}
