# SPDX-License-Identifier: Apache-2.0
"""Attach the native ChannelBook to the verified V7 board and panel services."""
from pathlib import Path
import shutil

HERE = Path(__file__).resolve().parent


def integrate(v, rep):
    for source, destination in (
        ("channelbook.h", "include/channelbook.h"),
        ("channelbook.c", "src/channelbook.c"),
        ("test_channelbook.c", "tests/test_channelbook.c"),
        ("replay_channelbook.py", "tools/replay_channelbook.py"),
    ):
        shutil.copyfile(HERE / source, v / destination)
    rep("Makefile", "FEATURES = BK_SPECTRUM DOPPLER CW FT8 SI4732 WX APRS",
        "CHANNEL_BOOK ?= 1\nFEATURES = BK_SPECTRUM DOPPLER CW FT8 SI4732 WX APRS CHANNEL_BOOK")
    rep("Makefile", "$(APP) $(DSP) $(AF_SCOPE_SRC) $(wildcard board/*.c)",
        "$(APP) $(DSP) $(AF_SCOPE_SRC) $(CHANNEL_BOOK_SRC) $(wildcard board/*.c)")
    rep("Makefile", "DSP =\n", "DSP =\nifeq ($(CHANNEL_BOOK),1)\nCHANNEL_BOOK_SRC = src/channelbook.c\nendif\n")
    with (v / "Makefile").open("a", encoding="utf-8") as output:
        output.write("""
ifeq ($(CHANNEL_BOOK),1)
.PHONY: test-channelbook
test: test-channelbook
test-channelbook: $(BUILD)/channelbook-test
	$(BUILD)/channelbook-test
$(BUILD)/channelbook-test: tests/test_channelbook.c src/channelbook.c src/decimal.c $(HEADERS) Makefile
	@mkdir -p $(@D)
	$(HOST_CC) $(INCLUDES) $(DEFINES) $(HOST_FLAGS) -std=c11 -Wall -Wextra -Werror tests/test_channelbook.c src/channelbook.c src/decimal.c -o $@
endif
""")
    rep("include/receiver.h", "RECEIVE_APRS, RECEIVE_AF_SCOPE", "RECEIVE_APRS, RECEIVE_AF_SCOPE, RECEIVE_CHANNEL_BOOK")
    rep("include/receiver.h", "void receiver_key(uint8_t key);", """void receiver_key(uint8_t key);
#if K10_FEATURE_CHANNEL_BOOK
uint16_t receiver_channelbook_selection(void);
bool receiver_channelbook_exit_requested(void);
#endif""")
    rep("board/receiver.c", '#include "receiver.h"', '#include "receiver.h"\n#if K10_FEATURE_CHANNEL_BOOK\n#include "channelbook.h"\n#endif')
    rep("board/receiver.c", "static union {\n", "static union {\n#if K10_FEATURE_CHANNEL_BOOK\n    struct channelbook book;\n#endif\n")
    rep("board/receiver.c", "    switch (cmd) {\n", """    switch (cmd) {
#if K10_FEATURE_CHANNEL_BOOK
    case RECEIVE_CHANNEL_BOOK:
        if ((arg0 >= CHANNEL_COUNT && arg0 != VFO_INDEX) || (arg1 & ~0x7fu) || mode != RECEIVE_IDLE)
            return RECEIVER_BAD_ARGUMENT;
        /* This is a directory, not a new RF acquisition. Keep the active
         * channel tuned and its squelch running while lending the workspace.
         * Background APRS is the only IDLE owner of that union. */
#if K10_FEATURE_APRS
        receiver_background_audio_stop();
        aprs_workspace = false;
#endif
        channelbook_open(&acquisition.book, (uint16_t)arg0, (uint8_t)arg1);
        status_text = NULL;
        mode = RECEIVE_CHANNEL_BOOK;
        return RECEIVER_OK;
#endif
""")
    rep("board/receiver.c", "    switch (mode) {\n", """    switch (mode) {
#if K10_FEATURE_CHANNEL_BOOK
    case RECEIVE_CHANNEL_BOOK:
        bk4829_squelch_poll(now);
        channelbook_poll(&acquisition.book, now);
        break;
#endif
""")
    rep("board/receiver.c", "uint32_t receiver_refresh_period(void)\n{", """uint32_t receiver_refresh_period(void)
{
#if K10_FEATURE_CHANNEL_BOOK
    if (mode == RECEIVE_CHANNEL_BOOK) return 100u;
#endif""")
    rep("board/receiver.c", "bool receiver_refresh_needed(void)\n{", """bool receiver_refresh_needed(void)
{
#if K10_FEATURE_CHANNEL_BOOK
    if (mode == RECEIVE_CHANNEL_BOOK) return acquisition.book.dirty;
#endif""")
    rep("board/receiver.c", "void receiver_key(uint8_t key)\n{", """#if K10_FEATURE_CHANNEL_BOOK
uint16_t receiver_channelbook_selection(void)
{
    return mode == RECEIVE_CHANNEL_BOOK ? channelbook_take_selection(&acquisition.book) : VFO_INDEX;
}

bool receiver_channelbook_exit_requested(void)
{
    return mode == RECEIVE_CHANNEL_BOOK && channelbook_exit_requested(&acquisition.book);
}
#endif

void receiver_key(uint8_t key)
{
#if K10_FEATURE_CHANNEL_BOOK
    if (mode == RECEIVE_CHANNEL_BOOK) {
        channelbook_key(&acquisition.book, key);
        return;
    }
#endif""")
    rep("board/receiver.c", "    memset(fb, 0, 1024);\n", """    memset(fb, 0, 1024);
#if K10_FEATURE_CHANNEL_BOOK
    if (mode == RECEIVE_CHANNEL_BOOK) {
        channelbook_draw(&acquisition.book, fb, now);
        acquisition.book.dirty = false;
        return true;
    }
#endif
""")
    # A ChannelBook MENU confirmation is the only path that changes the active
    # memory. Re-read it and use the normal panel transaction/tuning semantics.
    rep("src/panel.c", "    if (receiver_active()) {\n#if K10_HAS_FM_RADIO", """    if (receiver_active()) {
#if K10_FEATURE_CHANNEL_BOOK
        if (receiver_current() == RECEIVE_CHANNEL_BOOK) {
            receiver_key(key);
            uint16_t target = receiver_channelbook_selection();
            if (receiver_channelbook_exit_requested() || target < CHANNEL_COUNT) {
                exit_feature();
                if (target < CHANNEL_COUNT) {
                    struct channel channel;
                    if (channels_valid(target, enabled_bands) && channels_read(target, &channel))
                        activate(side, &channel, target, now);
                    else
                        notice = "CHANNEL UNAVAILABLE";
                }
            }
            return;
        }
#endif
#if K10_HAS_FM_RADIO""")
    rep("src/panel.c", "#if K10_FEATURE_AF_SCOPE\n        if (key == 15u)", """#if K10_FEATURE_CHANNEL_BOOK
        if (key == 14u) {
            uint16_t current = side->index < CHANNEL_COUNT ? side->index : VFO_INDEX;
            if (receiver_start(RECEIVE_CHANNEL_BOOK, current, enabled_bands, now) != RECEIVER_OK)
                notice = "CHANNEL BOOK FAILED";
            return;
        }
#endif
#if K10_FEATURE_AF_SCOPE
        if (key == 15u)""")
    rep("src/panel.c", "    if (!receiver_active() && bk4829_receiving()) return PANEL_RX;", """    if ((!receiver_active()
#if K10_FEATURE_CHANNEL_BOOK
         || receiver_current() == RECEIVE_CHANNEL_BOOK
#endif
        ) && bk4829_receiving()) return PANEL_RX;""")
    rep("src/panel.c", '#if K10_FEATURE_AF_SCOPE\n        frontpanel_draw_text(framebuffer, 0, "K10 MENU  # AF SCOPE", true);', """#if K10_FEATURE_CHANNEL_BOOK && K10_FEATURE_AF_SCOPE
        frontpanel_draw_text(framebuffer, 0, "K10 *BOOK #AF SCOPE", true);
#elif K10_FEATURE_CHANNEL_BOOK
        frontpanel_draw_text(framebuffer, 0, "K10 MENU *CHANNELBOOK", true);
#elif K10_FEATURE_AF_SCOPE
        frontpanel_draw_text(framebuffer, 0, "K10 MENU  # AF SCOPE", true);""")
