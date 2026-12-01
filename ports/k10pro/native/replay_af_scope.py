#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run the linked native AF Scope against V7's original RF/ADC model."""
import argparse, json, math
from pathlib import Path
from replay_arm import Lab, APP_BASE, DMA_ISR
from replay_panel import PanelModel, VFO_A
from replay_power_switch import PowerCycle
from unicorn.arm_const import UC_ARM_REG_R1, UC_ARM_REG_PC
MODE=10
TIM15_CR1=0x40014000
DMA_CCR1=0x40020008
class ScopePanel(PanelModel):
    """Exercise the native key path and held PTT, not just receiver_start."""
    def keypad(self):
        value=super().keypad()
        if self.ms in (136,144):
            # Model a debounced PTT press in addition to raw low input.
            address=self.uc.reg_read(UC_ARM_REG_R1)
            self.uc.mem_write(address+3,b"\x04" if self.ms==136 else b"\x00")
        return value

    def idle(self):
        if self.ms==128:
            assert self.read32(TIM15_CR1)&1
        if self.ms in (136,144,152):
            assert self.read32(TIM15_CR1)==0 and self.read32(DMA_CCR1)==0
        return super().idle()

    def check(self):
        self.keys={8:(17,False),16:(15,False),136:(255,True),144:(255,True)}
        self.expected={0:(VFO_A,0x6142,False),136:(VFO_A,0x6142,False),
                       144:(VFO_A,0x6142,False),152:(VFO_A,0x6142,False)}
        self.feature_states={8:(0,True),16:(MODE,False),128:(MODE,False),
                             136:(0,False),144:(0,False),152:(0,False)}
        self.filters={}
        self.gnss_states={}
        self.end=160
        self.uc.emu_start(self.read32(APP_BASE+4),0,timeout=10000000,count=20000000)
        assert self.finished
        assert all(v==0x22 for reg,v in self.rf_writes if reg==0x36)
        assert all(not (v&0x20) for reg,v in self.rf_writes if reg==0x33)
        return {"menu_shortcut":True,"ptt_stops_active_dma":True,"held_ptt_no_tx":True,
                "restored_frequency_hz":self.freq}

def power_audio(elf,features):
    lab=PowerCycle(elf,set(features))
    lab.foreground(lab.read32(APP_BASE+4))
    assert lab.sample([1]) is False
    ctx=lab.uc.context_save()
    assert lab.call("receiver_start",MODE,145525000,1,100)==0
    lab.key(17,110) # spectrum view
    lab.call("receiver_poll",230)
    assert lab.read32(TIM15_CR1)&1
    lab.uc.context_restore(ctx)
    assert lab.sample([0]*7+[1])
    assert not lab.reset_requests
    lab.foreground(lab.uc.reg_read(UC_ARM_REG_PC))
    assert lab.reset_requests==[0x05FA0004]
    assert lab.read32(TIM15_CR1)==0 and lab.read32(DMA_CCR1)==0
    return True

def main():
    p=argparse.ArgumentParser()
    p.add_argument("elf",type=Path)
    p.add_argument("--output",type=Path,required=True)
    p.add_argument("--features",nargs="+",required=True)
    a=p.parse_args()
    lab=Lab(a.elf)
    assert lab.call("receiver_start",MODE,145525000,1,0)==0
    assert lab.freq==145525000 and lab.rf_register[0x43]==0x345c
    assert lab.read32(TIM15_CR1)==0
    lab.call("receiver_poll",120)
    assert lab.read32(TIM15_CR1)&1 and lab.read32(DMA_CCR1)&1
    for b in range(5):
        lab.pcm([int(10000*math.sin(2*math.pi*650*(96*b+i)/8000)) for i in range(96)],132+b*12)
    assert lab.read32(TIM15_CR1)==0 and lab.read32(DMA_CCR1)==0
    assert lab.call("receiver_refresh_needed")==1
    frame=lab.frame(190)
    assert sum(x!=0 for x in frame[128:640])>40
    assert lab.call("receiver_refresh_needed")==0
    lab.key(17,191)
    spectro=lab.frame(192)
    assert spectro!=frame and sum(x!=0 for x in spectro[128:640])>10
    lab.key(17,193)
    sono=lab.frame(194)
    assert sono!=spectro
    lab.key(17,195)
    lab.key(14,200)
    lab.call("receiver_poll",1000)
    assert lab.read32(TIM15_CR1)==0
    lab.key(14,1010)
    lab.call("receiver_poll",1130)
    assert lab.read32(TIM15_CR1)&1
    lab.write32(DMA_ISR,4|2)
    lab.call("receiver_poll",1142)
    assert lab.read32(TIM15_CR1)==0
    assert lab.call("receiver_refresh_needed")==1
    error_frame=lab.frame(1150)
    assert error_frame!=frame
    lab.key(0,1160)
    lab.call("receiver_poll",1280)
    assert lab.read32(TIM15_CR1)&1
    assert lab.call("receiver_stop")==1
    assert lab.read32(TIM15_CR1)==0 and lab.read32(DMA_CCR1)==0
    assert lab.call("receiver_current")==0
    report={"scope":"V7 linked Thumb instructions with modeled peripherals; not hardware",
            "frequency_hz":145525000,"audio_mode":"AM","blocks":5,"samples":480,
            "nominal_pcm_hz":8000,"capture_stops_before_render":True,"hold":True,
            "overrun_retry":True,"stop_releases_adc":True}
    report["native_panel"]=ScopePanel(a.elf,False,set(a.features)).check()
    report["spectro_sono_switch"]=True
    report["pb7_off_on_stops_audio_before_reset"]=power_audio(a.elf,a.features)
    a.output.write_text(json.dumps(report,indent=2)+"\n")
    print(json.dumps(report))
if __name__=="__main__":main()
