#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Apply checked K10 Pro dual-receiver integration to the pinned V7 tree."""
from pathlib import Path
import shutil

HERE = Path(__file__).resolve().parent


def integrate(v, rep):
    for name in ("broadcast_frontend.c", "broadcast_frontend.h"):
        shutil.copyfile(HERE / name, v / "board" / name)
    shutil.copyfile(HERE / "test_broadcast_frontend.c", v / "tests/test_broadcast_frontend.c")
    rep("Makefile", "ifeq ($(SI4732)$(BK1080),11)\n$(error Select one broadcast frontend: SI4732 or BK1080)\nendif",
        "# K10 Pro coexists: BK1080 ordinary FM, Si4732 spectrum and multiband.\n# board/broadcast_frontend.c owns runtime source arbitration.")
    rep("Makefile", "test: test-channelbook\n", """test: test-channelbook
ifeq ($(SI4732)$(BK1080),11)
.PHONY: test-broadcast-frontends
test: test-broadcast-frontends
test-broadcast-frontends: $(BUILD)/broadcast-frontends-test
	@for fixture in warm-fm warm-si bk-stop-fault si-stop-fault missing-bk missing-si shutdown-fault sync-fault; do $(BUILD)/broadcast-frontends-test $$fixture || exit $$?; done
$(BUILD)/broadcast-frontends-test: tests/test_broadcast_frontend.c board/broadcast_frontend.c board/broadcast_frontend.h $(HEADERS) Makefile
	@mkdir -p $(BUILD)
	$(HOST_CC) $(INCLUDES) $(DEFINES) $(HOST_FLAGS) -std=c11 -Wall -Wextra -Werror tests/test_broadcast_frontend.c board/broadcast_frontend.c -o $@
endif
""")

    # Both chip drivers use only the evidenced K10 PB8/PB9 bus. Probe must
    # synchronize a chip which survived an MCU-only reset without enabling it.
    rep("board/bk1080.h", "bool bk1080_power_down(void);",
        "bool bk1080_power_down(void);\n/* ID probe and POWER_DOWN; no full initialization or tuning. */\nbool bk1080_probe(void);")
    bus = """    mmio_modify32(K10_RCC_BASE + 0x34u, 0, 2u);
    (void)mmio_read32(K10_RCC_BASE + 0x34u);
    mmio_modify32(OTYPER, 0, BUS);
    lines(BUS, true);
    mmio_modify32(PULL, 0x000f0000, 0x00050000);
    mmio_modify32(MODER, 0x000f0000, 0x00050000);
"""
    rep("board/bk1080.c", bus, "    bus_init();\n")
    rep("board/bk1080.c", "static bool power_up(void)\n{", """static void bus_init(void)
{
""" + bus + """}

bool bk1080_probe(void)
{
    if (powered)
        return !stop_failed;
    uint16_t outputs = bk4829_read_register(0x33);
    if (outputs == 0xffffu)
        return false;
    previous_output = (outputs & (1u << 2)) != 0;
    bk4829_set_output(OUTPUT, true);
    bus_init();
    uint16_t id;
    if (!transfer(1, &id, true) || id != 0x1080u) {
        bk4829_set_output(OUTPUT, previous_output);
        return false;
    }
    powered = true; /* External state was unknown, even on a fresh MCU boot. */
    return bk1080_power_down();
}

static bool power_up(void)
{""")
    si = "third_party/k10pro/firmware/src/si4732.c"
    rep("third_party/k10pro/firmware/include/k10/si4732.h",
        "bool si4732_power_down(void);", """bool si4732_power_down(void);
/* Synchronize after MCU-only reset, without POWER_UP. Any failed read leaves
 * external state unknown and blocks source handoff, including address NACK. */
bool si4732_sync_power_down(void);""")
    init_bus = """    bus_ready = false;
    part_confirmed = false;
    last_status = 0u;
    mmio_modify32(K10_RCC_BASE + RCC_IOPENR, 0u, UINT32_C(2));
    (void)mmio_read32(K10_RCC_BASE + RCC_IOPENR);
    /* Configure open drain before switching to output, with both latches high.
     * Internal pulls supplement board pull-ups; no unknown GPIO is changed. */
    mmio_modify32(K10_GPIOB_BASE + GPIO_OTYPER, 0u, BUS_MASK);
    release_line(BUS_MASK);
    mmio_modify32(K10_GPIOB_BASE + GPIO_PUPDR, BUS_MODE_MASK, BUS_OUTPUT_MODE);
    mmio_modify32(K10_GPIOB_BASE + GPIO_OSPEEDR, BUS_MODE_MASK, 0u);
    mmio_modify32(K10_GPIOB_BASE + GPIO_MODER, BUS_MODE_MASK, BUS_OUTPUT_MODE);
    hal_delay_us(HALF_PERIOD_US);
    if (!line_high(BUS_MASK))
        return fail(SI4732_BUS_STUCK);
    bus_ready = true;
"""
    rep(si, init_bus, "    if (!bus_init())\n        return false;\n")
    rep(si, "bool si4732_init(void)\n{\n    if (am_active", """static bool bus_init(void)
{
""" + init_bus + """    return true;
}

bool si4732_sync_power_down(void)
{
    if (!bus_init())
        return false;
    uint8_t status;
    if (!read_packet(&status, 1u))
        return false;
    powered_up = true; /* The responding chip may have survived MCU reset. */
    return si4732_power_down();
}

bool si4732_init(void)
{
    if (am_active""")
    rep(si, """    if (!write_packet(power_up, sizeof power_up) || !wait_cts())
        return false;
""", """    /* A packet/STOP error cannot prove that POWER_UP was not accepted. */
    powered_up = true;
    if (!write_packet(power_up, sizeof power_up) || !wait_cts())
        return false;
""")
    rep(si, """    powered_up = true;
    struct si4732_revision revision;
    return si4732_get_revision(&revision);
}""", """    struct si4732_revision revision;
    return si4732_get_revision(&revision);
}""")
    rep(si, """    if (!write_packet(up, sizeof up))
        return false;
    powered_up = am_active = true;
    patch_mode = patched;
    if (!wait_cts())
""", """    /* Track possible analog activation before the command, including a
     * failed STOP after the final byte. Handoff then requires POWER_DOWN. */
    powered_up = am_active = true;
    patch_mode = patched;
    if (!write_packet(up, sizeof up) || !wait_cts())
""")
    rep(si, "bool si4732_power_down(void) { return true; }",
        "bool si4732_power_down(void) { return true; }\nbool si4732_sync_power_down(void) { return true; }")

    # Compile-time presence alone cannot select a live scan/tuning backend.
    rep("board/fm_radio.h", """#if K10_FEATURE_BK1080
    struct bk1080_seek recent;
#else
    bool busy;
#endif""", """#if K10_FEATURE_BK1080
    struct bk1080_seek recent;
#endif
#if K10_FEATURE_SI4732
    bool busy;
#endif""")
    rep("board/fm_radio.c", """#if K10_FEATURE_BK1080
#define fm_tune bk1080_tune
#define fm_power_down bk1080_power_down
#define fm_prepare() true
#else
#include "broadcast.h"
#include "k10/si4732.h"
#define fm_tune si4732_fm_listen_tune
#define fm_power_down si4732_power_down
#define fm_prepare() (si4732_init() && si4732_fm_setup(broadcast_reference_clock()))
#endif""", """#include "broadcast_frontend.h"
#if K10_FEATURE_SI4732
#include "k10/si4732.h"
#endif
#define fm_tune broadcast_frontend_fm_tune
#define fm_power_down broadcast_frontend_power_down
#define fm_prepare broadcast_frontend_fm_prepare""")
    rep("board/fm_radio.c", "    freq -= freq % 10u;", "    if (broadcast_frontend_is_bk())\n        freq -= freq % 10u;")
    rep("board/fm_radio.c", "    if (r->scan.busy) {", "    if (!broadcast_frontend_is_bk() && r->scan.busy) {")
    rep("board/fm_radio.c", """    r->scan.busy = true;
    if (!si4732_fm_seek(r->low, r->high, r->step, r->scan.direction > 0)) {
        scan_failed(r, "SCAN TUNE FAILED");
        return;
    }
    due = hal_millis() + SI_SEEK_TIMEOUT_MS;""", """    if (!broadcast_frontend_is_bk()) {
        r->scan.busy = true;
        if (!si4732_fm_seek(r->low, r->high, r->step, r->scan.direction > 0)) {
            scan_failed(r, "SCAN TUNE FAILED");
            return;
        }
        due = hal_millis() + SI_SEEK_TIMEOUT_MS;
    }""")
    rep("board/fm_radio.c", "    if (!bk1080_seek_seed(&scan->recent, all ? r->low : r->frequency)) {",
        "    if (broadcast_frontend_is_bk() &&\n        !bk1080_seek_seed(&scan->recent, all ? r->low : r->frequency)) {")
    rep("board/fm_radio.c", """#if K10_FEATURE_BK1080
    if ((int32_t)(now - scan->due) < 0)
        return;
    enum bk1080_station sample = bk1080_seek_test(&scan->recent, scan->frequency, r->low);
    if (sample == BK1080_READ_FAILED) {
        scan_failed(r, "SCAN READ FAILED");
        return;
    }
    bool hit = sample == BK1080_STATION;
    bool ended = scan->frequency == r->high;
#else
    uint16_t frequency;
    int sample = si4732_fm_seek_poll(&frequency);
    /* 无信号且 50 kHz 步进时，整段 22 MHz 最坏约 35 秒。 */
    if (!sample && (int32_t)(now - scan->due) < 0)
        return;
    if (sample <= 0 || frequency < r->low || frequency > r->high) {
        scan_failed(r, "SCAN READ FAILED");
        return;
    }
    scan->busy = false;
    scan->frequency = frequency;
    bool hit = sample == 2;
    bool ended = !hit || frequency == r->high;
#endif""", """    bool hit, ended;
#if K10_FEATURE_BK1080
    if (broadcast_frontend_is_bk()) {
        if ((int32_t)(now - scan->due) < 0)
            return;
        enum bk1080_station sample = bk1080_seek_test(&scan->recent, scan->frequency, r->low);
        if (sample == BK1080_READ_FAILED) {
            scan_failed(r, "SCAN READ FAILED");
            return;
        }
        hit = sample == BK1080_STATION;
        ended = scan->frequency == r->high;
    }
#if K10_FEATURE_SI4732
    else
#endif
#endif
#if K10_FEATURE_SI4732
    {
        uint16_t frequency;
        int sample = si4732_fm_seek_poll(&frequency);
        /* Si hardware seek is asynchronous, including the 50 kHz full band. */
        if (!sample && (int32_t)(now - scan->due) < 0)
            return;
        if (sample <= 0 || frequency < r->low || frequency > r->high) {
            scan_failed(r, "SCAN READ FAILED");
            return;
        }
        scan->busy = false;
        scan->frequency = frequency;
        hit = sample == 2;
        ended = !hit || frequency == r->high;
    }
#endif""")
    rep("board/fm_radio.c", """        if (!station(r, r->frequency))
            return;
#else
        bk4829_set_audio_gate(true);
#endif""", """        if (!broadcast_frontend_is_bk() && !station(r, r->frequency))
            return;
#endif
        bk4829_set_audio_gate(true);""")
    rep("board/fm_radio.c", """    r->step = K10_FEATURE_BK1080 ? 10u : header[3] == 0 ? 5u : header[3] == 2 ? 20u : 10u;""", """    bk4829_set_audio_gate(false);
    if (!bk4829_probe() || !fm_prepare())
        return false;
    r->step = broadcast_frontend_is_bk() ? 10u : header[3] == 0 ? 5u : header[3] == 2 ? 20u : 10u;""")
    rep("board/fm_radio.c", """    bk4829_set_audio_gate(false);
    if (!bk4829_probe() || !fm_prepare())
        return false;
    uint8_t priority;""", "    uint8_t priority;")
    rep("board/fm_radio.c", "    bool prepared = fm_prepare();", """    bool prepared = fm_prepare();
    if (prepared && broadcast_frontend_is_bk())
        r->step = 10u;""")
    rep("board/fm_radio.c", '        frontpanel_draw_text(fb, 6, "4 AUTO PRESET", false);', """#if K10_FEATURE_SI4732
        frontpanel_draw_text(fb, 6, "4 SCAN  # SI TOOLS", false);
#else
        frontpanel_draw_text(fb, 6, "4 AUTO PRESET", false);
#endif""")

    rep("board/receiver.c", '#include "fm_radio.h"', '#include "fm_radio.h"\n#include "broadcast_frontend.h"')
    rep("board/receiver.c", "if (mode == RECEIVE_FM && !si4732_power_down())",
        "if (mode == RECEIVE_FM && !broadcast_frontend_power_down())")
    rep("board/receiver.c", """    if (fm && !si4732_init())
        return RECEIVER_NO_SI4732;""", """    if (fm && !broadcast_frontend_si_prepare()) {
        (void)broadcast_frontend_power_down();
        return RECEIVER_NO_SI4732;
    }""")
    rep("board/receiver.c", """        if (!fm_radio_open(&acquisition.fm_radio)) {
#if K10_FEATURE_SI4732
            (void)si4732_power_down();
            return RECEIVER_NO_SI4732;
#else
            return RECEIVER_IO_ERROR;
#endif
        }""", """        if (!fm_radio_open(&acquisition.fm_radio)) {
            (void)broadcast_frontend_power_down();
            return RECEIVER_IO_ERROR;
        }""")
    rep("board/receiver.c", """            bk4829_rx_off();
        }
        return RECEIVER_IO_ERROR;
    }
    mode = cmd;""", """            bk4829_rx_off();
        }
#if K10_FEATURE_SI4732
        if (fm)
            (void)broadcast_frontend_power_down();
#endif
        return RECEIVER_IO_ERROR;
    }
    mode = cmd;""")
    rep("board/receiver.c", """#if K10_HAS_SPECTRUM
#if K10_FEATURE_BK_SPECTRUM
    case RECEIVE_SPECTRUM:
#endif
#if K10_FEATURE_SI4732
    case RECEIVE_FM:
#endif
        return begin_spectrum(cmd, arg0, arg1);
#endif""", """#if K10_FEATURE_BK_SPECTRUM
    case RECEIVE_SPECTRUM:
        return begin_spectrum(cmd, arg0, arg1);
#endif
#if K10_FEATURE_SI4732
    case RECEIVE_FM: {
        enum receiver_result result = begin_spectrum(cmd, arg0, arg1);
#if K10_FEATURE_BK1080
        if (result == RECEIVER_NO_SI4732)
            return receiver_start(RECEIVE_FM_RADIO, 0, 0, now);
#endif
        return result;
    }
#endif""")
    rep("board/receiver.c", "void receiver_key(uint8_t key)\n{", """#if K10_HAS_FM_RADIO
static void broadcast_return_rx(void)
{
    bool off = broadcast_frontend_power_down();
    mode = RECEIVE_IDLE;
    status_text = NULL;
    panel_wake_rx(hal_millis());
    if (!panel_broadcast_rx_tune() || !off)
        bk4829_set_audio_gate(false);
}
#endif

void receiver_key(uint8_t key)
{""")
    rep("board/receiver.c", """    if (mode == RECEIVE_FM_RADIO) {
        fm_radio_key(&acquisition.fm_radio, key);""", """    if (mode == RECEIVE_FM_RADIO) {
#if K10_FEATURE_SI4732
        if (key == 15u && !acquisition.fm_radio.edit && !acquisition.fm_radio.scan.mode) {
            if (receiver_start(RECEIVE_FM, 87500000u, 200000u, hal_millis()) != RECEIVER_OK &&
                receiver_start(RECEIVE_FM_RADIO, 0, 0, hal_millis()) != RECEIVER_OK) {
                /* Both checked opens failed: restore the actual RX channel,
                 * not an FM page with an uninitialized acquisition union. */
                broadcast_return_rx();
            }
            return;
        }
#endif
        fm_radio_key(&acquisition.fm_radio, key);""")
    rep("board/receiver.c", """            memset(&acquisition.fm_radio, 0, sizeof acquisition.fm_radio);
            mode = RECEIVE_FM_RADIO;
""", "            broadcast_return_rx();\n")
    rep("board/broadcast.c", '#include "broadcast.h"', '#include "broadcast.h"\n#include "broadcast_frontend.h"')
    rep("board/broadcast.c", "    (void)si4732_power_down();", "    (void)broadcast_frontend_power_down();")
    rep("board/broadcast.c", "    bool off = si4732_power_down();", "    bool off = broadcast_frontend_power_down();")
    rep("board/broadcast.c", """    } else if (reuse) {
""", """    } else if (broadcast_frontend_current() != BROADCAST_CHIP_SI4732 &&
               !broadcast_frontend_si_prepare()) {
        failed("SI4732 START FAILED");
    } else if (reuse) {
""")

    # PB7 remains an unconditional foreground SYSRESETREQ. Do not call
    # receiver_stop here: its ordinary exits may save preset/settings NOR.
    rep("src/main.c", '#include "receiver.h"', '#include "receiver.h"\n#include "broadcast_frontend.h"')
    rep("src/main.c", """            hal_system_reset();
""", """#if K10_HAS_FM_RADIO
            (void)broadcast_frontend_power_down();
#endif
            hal_system_reset();
""")

    # The general panel replay mocks devices. The separate combined replay
    # deliberately bypasses these stubs and executes both linked drivers.
    rep("tools/replay_panel.py", "            self.replace('si4732_init', lambda: 1)", """            self.replace('si4732_init', lambda: 1)
            self.replace('si4732_power_down', lambda: 1)
            self.replace('si4732_sync_power_down', lambda: 1)""")
    rep("tools/replay_panel.py", "            self.replace('bk1080_tune', self.fm_tune)", """            self.replace('bk1080_probe', lambda: 1)
            self.replace('bk1080_tune', self.fm_tune)""")
    rep("tools/replay_panel.py", "bk_fm = key == 5 and 'BK1080' in self.enabled",
        "bk_fm = key == 5 and 'BK1080' in self.enabled and 'SI4732' not in self.enabled")
    rep("tools/replay_panel.py", "assert ('5 FM RADIO' in menu) == ('BK1080' in self.enabled)",
        "assert ('5 FM RADIO' in menu) == ('BK1080' in self.enabled and 'SI4732' not in self.enabled)")
