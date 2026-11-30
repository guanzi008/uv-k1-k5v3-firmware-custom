/* SPDX-License-Identifier: MIT */
#include "bridge.h"
#include "font.h"
#include "k10/display.h"
#include "k10/spi_nor.h"

uint8_t gStatusLine[LCD_WIDTH];
uint8_t gFrameBuffer[FRAME_LINES][LCD_WIDTH];
static uint8_t frame[DISPLAY_FRAMEBUFFER_SIZE];

KEY_Code_t k10_legacy_key(uint8_t native)
{
    if (native <= 9u) return (KEY_Code_t)native;
    switch (native) {
    case 17u: return KEY_MENU;
    case 12u: return KEY_UP;
    case 13u: return KEY_DOWN;
    case 18u: return KEY_EXIT;
    case 14u: return KEY_STAR;
    case 15u: return KEY_F;
    default: return KEY_INVALID; /* never alias A/B, VFO, BAND, PTT or side keys */
    }
}

static uint8_t *page_buffer(unsigned page)
{
    return page == 0u ? gStatusLine : gFrameBuffer[page-1u];
}
void k10_ui_clear(void)
{
    for (unsigned p=0;p<8u;++p)
        for (unsigned x=0;x<LCD_WIDTH;++x) page_buffer(p)[x]=0u;
}
void k10_ui_text(unsigned page, unsigned x, const char *text)
{
    if (!text || page>=8u || x>124u) return;
    uint8_t *dst=page_buffer(page);
    while (*text && x<=124u) {
        unsigned c=(uint8_t)*text++;
        if (c<32u || c>126u) c='?';
        for(unsigned i=0;i<3u;++i) dst[x+i]=gFont3x5[c-32u][i];
        dst[x+3u]=0u;
        x+=4u;
    }
}
bool k10_ui_present(void)
{
    for(unsigned p=0;p<8u;++p)
        for(unsigned x=0;x<LCD_WIDTH;++x) frame[p*LCD_WIDTH+x]=page_buffer(p)[x];
    return display_present(frame,sizeof frame);
}
static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}
static enum k10_record_status read_record(uint32_t address,unsigned index,struct k10_record *out)
{
    if (!out) return K10_RECORD_ARGUMENT;
    struct k10_record result={0};
    if (!spi_nor_read(K10_ATTRIBUTE_BASE+index,&result.attribute,1u) ||
        !spi_nor_read(address,result.raw,sizeof result.raw)) return K10_RECORD_IO;
    result.band=result.attribute&0x0fu;
    result.mode=result.raw[0x15];
    result.step=result.raw[0x0e];
    result.rx_10hz=le32(result.raw);
    result.offset_10hz=le32(result.raw+4);
    *out=result;
    return result.band<7u ? K10_RECORD_OK : K10_RECORD_UNUSED;
}
enum k10_record_status k10_read_channel(unsigned index,struct k10_record *out)
{
    if(index>=K10_CHANNEL_COUNT)return K10_RECORD_ARGUMENT;
    return read_record(index*K10_RECORD_SIZE,index,out);
}
enum k10_record_status k10_read_vfo(unsigned band,unsigned side,struct k10_record *out)
{
    if(band>=7u || side>=2u)return K10_RECORD_ARGUMENT;
    return read_record(K10_VFO_BASE+band*128u+side*K10_RECORD_SIZE,999u+band,out);
}
void k10_ascii_name(const struct k10_record *r,char out[11])
{
    if (!out) return;
    unsigned i=0;
    if(r) for(;i<10u;++i){
        uint8_t c=r->raw[0x18u+i];
        if(c==0u || c==0xffu)break;
        out[i]=(c>=32u && c<=126u)?(char)c:'?';
    }
    out[i]=0;
}
const char *k10_mode_name(uint8_t mode)
{
    static const char *const names[]={"FM","AM","SSB","CW"};
    return mode<4u?names[mode]:"UNKNOWN";
}
bool k10_navigate(struct k10_cursor *c,uint8_t native)
{
    if(!c)return false;
    unsigned count=c->vfo?K10_VFO_COUNT:K10_CHANNEL_COUNT;
    if(c->slot>=count)return false;
    unsigned old=c->slot;
    bool was_vfo=c->vfo;
    switch(native){
    case 12u:c->slot=(old+1u)%count;break;
    case 13u:c->slot=(old+count-1u)%count;break;
    case 11u:c->vfo=!was_vfo;c->slot=0;break;
    case 10u:if(was_vfo)c->slot^=1u;break;
    case 16u:if(was_vfo)c->slot=(old+2u)%count;break;
    default:break;
    }
    return old!=c->slot || was_vfo!=c->vfo;
}
bool k10_rf_read(const struct k10_rf_io *io,uint8_t reg,uint16_t *out)
{
    if(!io||!out||reg>0x7fu||!io->level||!io->output||!io->sample||!io->delay)
        return false;
    void *c=io->context;
    uint8_t cmd=reg|0x80u;
    uint16_t value=0;
    io->level(c,K10_RF_CS,true);
    io->level(c,K10_RF_SCK,false);
    io->output(c,true);
    io->delay(c);
    io->level(c,K10_RF_CS,false);
    for(unsigned i=0;i<8u;++i){
        io->level(c,K10_RF_SDATA,(cmd&0x80u)!=0);
        io->delay(c);io->level(c,K10_RF_SCK,true);io->delay(c);
        io->level(c,K10_RF_SCK,false);cmd=(uint8_t)(cmd<<1);
    }
    io->output(c,false);io->delay(c);
    for(unsigned i=0;i<16u;++i){
        io->level(c,K10_RF_SCK,true);io->delay(c);
        value=(uint16_t)((value<<1)|io->sample(c));
        io->level(c,K10_RF_SCK,false);io->delay(c);
    }
    /* Release CS before reclaiming SDATA: conservative new turnaround,
       not a claim of identical stock timing. */
    io->level(c,K10_RF_CS,true);io->delay(c);
    io->level(c,K10_RF_SDATA,true);io->output(c,true);
    io->level(c,K10_RF_SCK,true);
    *out=value;
    return true;
}
