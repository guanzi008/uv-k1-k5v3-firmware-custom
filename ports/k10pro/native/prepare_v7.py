#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Stage an exact v7 source tree, then apply narrow, checked integration edits.
Does not modify the source checkout or publish a firmware image.
"""
import argparse
import io
from pathlib import Path
import shutil
import subprocess
import tarfile
from integrate_channelbook import integrate as integrate_channelbook
from integrate_broadcast import integrate as integrate_broadcast

REV="ebbd2104f4e347df5bd752d9cb5d182ba4d87d2f"
HERE=Path(__file__).resolve().parent
def edit(root,path,old,new):
    f=root/path
    s=f.read_text(encoding="utf-8")
    if s.count(old)!=1:
        raise SystemExit(f"{path}: expected unique anchor, got {s.count(old)}: {old[:120]!r}")
    f.write_text(s.replace(old,new,1),encoding="utf-8")

def stage(source,dest):
    if dest.exists():
        raise SystemExit(f"refusing to replace existing stage: {dest}")
    actual=subprocess.check_output(["git","-C",str(source),"rev-parse","HEAD"],text=True).strip()
    if actual!=REV:
        raise SystemExit(f"V7 ref mismatch: {actual} != {REV}")
    data=subprocess.check_output(["git","-C",str(source),"archive",REV,"v7"])
    dest.mkdir(parents=True)
    with tarfile.open(fileobj=io.BytesIO(data)) as t:
        t.extractall(dest,filter="data")
    v=dest/"v7"
    for src,dst in (("af_scope.h","include/af_scope.h"),("af_scope.c","src/af_scope.c"),
                    ("af_spectro.h","include/af_spectro.h"),("af_spectro.c","src/af_spectro.c"),
                    ("test_af_spectro.c","tests/test_af_spectro.c"),
                    ("boot_contract.py","tools/boot_contract.py"),
                    ("channel_display.c","src/channel_display.c"),
                    ("replay_fonts.py","tools/replay_fonts.py"),
                    ("replay_broadcast_combined.py","tools/replay_broadcast_combined.py"),
                    ("test_af_scope.c","tests/test_af_scope.c"),("replay_af_scope.py","tools/replay_af_scope.py")):
        shutil.copyfile(HERE/src,v/dst)
    def rep(path,old,new):edit(v,path,old,new)
    rep("Makefile","FW_VERSION := K10V7","FW_VERSION := K10F4P6\nCPS_VERSION ?= 8.01.F4P6\nAF_SCOPE ?= 1\n$(if $(and $(filter 1,$(words $(AF_SCOPE))),$(filter 0 1,$(AF_SCOPE))),,$(error AF_SCOPE must be 0 or 1))")
    rep("Makefile","DEFINES += -DK10_FEATURE_BK1080=$(BK1080)","DEFINES += -DK10_FEATURE_BK1080=$(BK1080) -DK10_FEATURE_AF_SCOPE=$(AF_SCOPE)")
    rep("Makefile","DSP =\n","DSP =\nifeq ($(AF_SCOPE),1)\nDSP += src/af_scope.c\nendif\n")
    # AF Scope depends on the native drawing and formatter functions. Keep
    # it out of the unmodified v7 host DSP test source list.
    rep("Makefile","DSP += src/af_scope.c","AF_SCOPE_SRC = src/af_scope.c src/af_spectro.c")
    rep("Makefile","$(APP) $(DSP) $(wildcard board/*.c)","$(APP) $(DSP) $(AF_SCOPE_SRC) $(wildcard board/*.c)")
    rep("board/receive_board.h","#define K10_HAS_ADC (K10_FEATURE_CW || K10_FEATURE_FT8 || K10_FEATURE_APRS)",
        "#define K10_HAS_ADC (K10_FEATURE_CW || K10_FEATURE_FT8 || K10_FEATURE_APRS || K10_FEATURE_AF_SCOPE)")
    rep("include/receiver.h","RECEIVE_CPS, RECEIVE_FM_RADIO, RECEIVE_APRS","RECEIVE_CPS, RECEIVE_FM_RADIO, RECEIVE_APRS, RECEIVE_AF_SCOPE")
    rep("board/receiver.c",'#include "receiver.h"','#include "receiver.h"\n#if K10_FEATURE_AF_SCOPE\n#include "af_scope.h"\n#endif')
    rep("board/receiver.c","static union {\n","static union {\n#if K10_FEATURE_AF_SCOPE\n    struct af_scope scope;\n#endif\n")
    rep("board/receiver.c","    switch (cmd) {\n","""    switch (cmd) {
#if K10_FEATURE_AF_SCOPE
    case RECEIVE_AF_SCOPE:
        if (!bk4829_frequency_supported(arg0) || (arg1 & ~0x103u) || (arg1 & 3u) > BK4829_AUDIO_USB)
            return RECEIVER_BAD_ARGUMENT;
        if (!stop_for(cmd) || !bk4829_probe())
            return RECEIVER_IO_ERROR;
        bk4829_set_channel_audio((enum bk4829_audio)(arg1 & 3u), (arg1 & 0x100u) != 0);
        if (!bk4829_tune_rx_hz(arg0)) {
            receiver_stop();
            return RECEIVER_IO_ERROR;
        }
        bk4829_set_audio_gate(false);
        af_scope_reset(&acquisition.scope);
        acquisition.scope.next_ms = now + 120u;
        mode = RECEIVE_AF_SCOPE;
        return RECEIVER_OK;
#endif
""")
    rep("board/receiver.c","void receiver_poll(uint32_t now)\n{","""#if K10_FEATURE_AF_SCOPE
static void scope_abort_capture(struct af_scope *s, uint32_t now)
{
    if (s->capturing) {
        rx_adc_stop();
        s->capturing = false;
        s->count = 0;
    }
    s->next_ms = now + 120u;
}
static void scope_poll(uint32_t now)
{
    struct af_scope *s = &acquisition.scope;
    if (s->hold || status_text)
        return;
    if (!s->capturing) {
        if ((int32_t)(now - s->next_ms) < 0)
            return;
        s->count = 0;
        s->spec_fed = false;
        if (!rx_adc_start()) {
            status_text = "ADC START FAILED";
            s->dirty = true;
            return;
        }
        s->capturing = true;
        last_audio_ms = now;
        return;
    }
    int16_t pcm[RX_PCM_BLOCK];
    int result = rx_adc_take(pcm);
    if (result < 0 || (result == 0 && now - last_audio_ms > 100u)) {
        scope_abort_capture(s, now);
        status_text = result < 0 ? "ADC DMA OVERRUN" : "ADC NO SAMPLES";
        s->dirty = true;
        return;
    }
    if (result == 0)
        return;
    last_audio_ms = now;
    if (af_scope_push(s, pcm, RX_PCM_BLOCK)) {
        /* Do not run analysis or LCD writes while the next DMA half fills. */
        rx_adc_stop();
        s->capturing = false;
        af_scope_finish(s);
        s->next_ms = now + 250u;
    }
}
#endif

void receiver_poll(uint32_t now)
{""")
    rep("board/receiver.c","    switch (mode) {\n","""    switch (mode) {
#if K10_FEATURE_AF_SCOPE
    case RECEIVE_AF_SCOPE:
        scope_poll(now);
        break;
#endif
""")
    rep("board/receiver.c","    return spectrum_mode() ? 100u : 250u;","""#if K10_FEATURE_AF_SCOPE
    if (mode == RECEIVE_AF_SCOPE) return 100u;
#endif
    return spectrum_mode() ? 100u : 250u;""")
    rep("board/receiver.c","bool receiver_refresh_needed(void)\n{","""bool receiver_refresh_needed(void)
{
#if K10_FEATURE_AF_SCOPE
    if (mode == RECEIVE_AF_SCOPE)
        return acquisition.scope.dirty && !acquisition.scope.capturing;
#endif""")
    rep("board/receiver.c","void receiver_key(uint8_t key)\n{","""void receiver_key(uint8_t key)
{
#if K10_FEATURE_AF_SCOPE
    if (mode == RECEIVE_AF_SCOPE) {
        struct af_scope *s = &acquisition.scope;
        if (key != 0 && key != 4 && key != 12 && key != 13 && key != 14 && key != 17)
            return;
        scope_abort_capture(s, hal_millis());
        if (key == 0) {
            uint8_t view=s->view;
            af_scope_reset(s);
            s->view=view;
            s->next_ms = hal_millis() + 120u;
            status_text = NULL;
        } else if (key == 14) s->hold = !s->hold;
        else if (key == 17) af_scope_view(s);
        else if (s->view) {
            if(key==12 && s->spectro.range>40u) s->spectro.range-=20u;
            if(key==13 && s->spectro.range<80u) s->spectro.range+=20u;
        } else {
            if (key == 4) s->falling = !s->falling;
            else if (key == 12 && s->spp > 1) --s->spp;
            else if (key == 13 && s->spp < 3) ++s->spp;
            if (s->count == AF_SCOPE_SAMPLES)
                af_scope_analyze(s);
            else s->ready = false;
        }
        s->dirty = true;
        return;
    }
#endif""")
    rep("board/receiver.c","    memset(fb, 0, 1024);\n","""    memset(fb, 0, 1024);
#if K10_FEATURE_AF_SCOPE
    if (mode == RECEIVE_AF_SCOPE) {
        if (status_text) {
            frontpanel_draw_text(fb,0,"AF SCOPE ERROR",true);
            frontpanel_draw_text(fb,2,status_text,false);
            frontpanel_draw_text(fb,7,"0 RETRY  EXIT",false);
        } else af_scope_draw(&acquisition.scope, fb, bk4829_rx_hz());
        acquisition.scope.dirty = false;
        return true;
    }
#endif
""")
    rep("src/panel.c","        if (key == KEY_UP) {\n            if (!monitor)\n                scan_start(now);","""#if K10_FEATURE_AF_SCOPE
        if (key == 15u) {
            uint32_t hz = side->active.hz;
            if (side->active.audio == CHANNEL_CW)
                hz += cw_offset_hz / 10u * 10u;
            uint32_t option = side->active.audio >= CHANNEL_USB ? BK4829_AUDIO_USB :
                              side->active.audio == CHANNEL_AM ? BK4829_AUDIO_AM : BK4829_AUDIO_FM;
            if (side->active.narrow) option |= 0x100u;
            if (receiver_start(RECEIVE_AF_SCOPE, hz, option, now) != RECEIVER_OK) {
                (void)tune(&side->active);
                notice = "AF SCOPE FAILED";
            }
            return;
        }
#endif
        if (key == KEY_UP) {
            if (!monitor)
                scan_start(now);""")
    rep("src/panel.c",'        frontpanel_draw_text(framebuffer, 0, "K10 PRO V7   MENU MEM", true);',
        '#if K10_FEATURE_AF_SCOPE\n        frontpanel_draw_text(framebuffer, 0, "K10 MENU  # AF SCOPE", true);\n#else\n        frontpanel_draw_text(framebuffer, 0, "K10 PRO V7   MENU MEM", true);\n#endif')
    # The main loop must never perform a synchronous display transfer
    # during an AF DMA capture, including lock-status-driven redraws.
    rep("include/receiver.h","bool receiver_refresh_needed(void);",
        "bool receiver_refresh_needed(void);\n#if K10_FEATURE_AF_SCOPE\nbool receiver_af_capturing(void);\n#endif")
    rep("board/receiver.c","bool receiver_active(void)\n{","""#if K10_FEATURE_AF_SCOPE
bool receiver_af_capturing(void)
{
    return mode == RECEIVE_AF_SCOPE && acquisition.scope.capturing;
}
#endif
bool receiver_active(void)
{""")
    rep("src/main.c",'#include "receive_board.h"','#include "receive_board.h"\n#include "receiver.h"')
    rep("src/main.c","        if (hal_power_off_pending()) {\n","""        if (hal_power_off_pending()) {
#if K10_FEATURE_AF_SCOPE
            if (receiver_af_capturing())
                rx_adc_stop();
#endif
""")
    rep("src/main.c","        if (lcd && !splash && (panel_redraw(now) || shown_lock != key_lock_active())) {","""        if (lcd && !splash &&
#if K10_FEATURE_AF_SCOPE
            !receiver_af_capturing() &&
#endif
            (panel_redraw(now) || shown_lock != key_lock_active())) {""")
    integrate_channelbook(v, rep)
    integrate_broadcast(v, rep)
    # The owner explicitly requested a stock-CPS-format package. Keep the
    # custom application identity separate from its 8.01-family container tag.
    # This target packages local files only and never programs a radio.
    rep("Makefile", "--version $(FW_VERSION) --force", "--version $(CPS_VERSION) --force")
    rep("Makefile","cps: $(CPS)\n","""ifeq ($(EXPERIMENTAL_CONTAINER),1)
cps: $(CPS)
else
cps:
	@echo 'Unvalidated BL admission: no release container. Read BOOT-CONTRACT.md.' >&2
	@false
endif
""")
    shutil.copyfile(HERE.parent/"BOOT-CONTRACT.md",v/"BOOT-CONTRACT.md")
    print(f"V7 {REV} staged at {v}; K10 coexisting broadcast receivers, ChannelBook, AF Scope/Spectro, V6 fonts and PB7 boot contract applied")
    return v

if __name__=="__main__":
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--source",type=Path,required=True)
    ap.add_argument("--dest",type=Path,required=True)
    a=ap.parse_args()
    stage(a.source.resolve(),a.dest.resolve())
