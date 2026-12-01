#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run the linked native AF Scope against V7's original RF/ADC model."""
import argparse, json, math
from pathlib import Path
from replay_arm import Lab, DMA_CMAR, DMA_ISR, ADC_CR2, FRAME
MODE=10
TIM15_CR1=0x40014000
DMA_CCR1=0x40020008
def main():
    p=argparse.ArgumentParser()
    p.add_argument("elf",type=Path)
    p.add_argument("--output",type=Path,required=True)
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
    a.output.write_text(json.dumps(report,indent=2)+"\n")
    print(json.dumps(report))
if __name__=="__main__":main()
