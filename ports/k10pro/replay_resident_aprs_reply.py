#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Replay addressed APRS messages from DMA input to TIM16 and NOR."""

import argparse
from pathlib import Path

from unicorn import UC_HOOK_MEM_WRITE

from replay_resident_aprs import (
    INBOX, OUTBOX, TIM16, Beacon, address, afsk, beacon_nor, fcs, feed,
    frame, read_history, tone_words,
)
from replay_resident_audio import CONFIG, DMA, TIMER
from replay_resident_cps import model_nor_writes
from replay_resident_cw import Decoder
from replay_resident_gnss import GPS
from replay_resident_rx import CLOSE, OPEN

LOCAL = "N0CALL-7"
PEER = "K1XYZ-15"
REPEAT_TICKS = 3000
DELIVERY_TICKS = 30000
MESSAGE_INPUT = 0x20003600


def incoming(body, *, target=LOCAL, sender=PEER):
    call, _, ssid = sender.partition("-")
    payload = (address("APRS", 0) + address(call, int(ssid or 0), True) +
               b"\3\xf0:" + target.encode().ljust(9) + b":" + body)
    return payload + fcs(payload)


def reply_frame(body):
    return frame(b":" + PEER.encode().ljust(9) + b":" + body)


class ReplyRadio(Beacon):
    read32 = Beacon.read_word
    write32 = Beacon.write_word
    ack = Decoder.ack
    audio = Decoder.audio
    menu = GPS.menu
    visible_text = GPS.visible_text

    def __init__(self, elf, *, automatic=False, delay=0, text=b"HERE", monitor=False,
                 filter_mask=0x84):
        nor = beacon_nor()
        nor[0x1e007] = filter_mask
        nor[0x1e004] = 1  # Manual messages have numbers; service packets do not.
        nor[0x1e025:0x1e027] = bytes((automatic, delay))
        nor[0x1e0c8:0x1e0f8] = text.ljust(48, b"\xff")
        super().__init__(elf, nor)
        self.mutations = model_nor_writes(self)
        self.ignore("SYSTICK_DelayUs")
        self.ignore("BACKLIGHT_SetBrightness")
        self.write32(0x40021040, 1 << 9)
        self.write32(0x40021038, 1)
        self.write32(CONFIG, 0x4b)
        self.write32(TIMER + 0x2c, 77)
        self.cpu.hook_add(UC_HOOK_MEM_WRITE, self.ack, begin=DMA + 4, end=DMA + 4)
        self.block = 0
        self.set_value("gScreenToDisplay", 1)
        if monitor:
            self.menu(1, "收报文")
        else:
            self.menu(1, "后台包")
            self.set_value("gScreenToDisplay", 0)

    def hear(self, *packets):
        self.block = 0
        self.event(OPEN)
        assert self.call("K10_APRS_Capturing")
        for packet in packets:
            feed(self, afsk(packet, noise=25))
            assert not self.pa_enabled

    def close(self):
        self.event(CLOSE)
        self.call("APP_Update")
        assert not self.pa_enabled

    def wait_for_packet(self, ticks=15):
        while ticks and not self.pa_enabled:
            self.tick()
            ticks -= 1
        assert self.pa_enabled, (self.value("gGlobalSysTickCounter"), self.frequency)

    def send(self, packet):
        self.tick(5)
        assert self.read_word(TIM16) == 1
        expected = tone_words(packet)
        for index, word in enumerate(expected):
            self.interrupt()
            assert self.registers[0x71] == (word if index + 1 < len(expected) else 0), index
            if index % 12 == 11:
                self.tick()
        self.tick()
        self.restored()
        return len(expected)

    def advance(self, ticks):
        self.set_value("gGlobalSysTickCounter", self.value("gGlobalSysTickCounter") + ticks - 1)
        self.tick()


def verify(elf):
    received = incoming(b"HELLO{00Az7")
    ack = reply_frame(b"ack00Az7")
    auto_text = reply_frame(b"AA:HERE")
    bits = 0

    app = ReplyRadio(elf, automatic=True)
    app.hear(frame(b">REPORT"), received)
    assert read_history(app, 1) is None
    app.close()
    app.wait_for_packet()
    assert any(INBOX <= address < OUTBOX for address in app.mutations)
    assert read_history(app, 1) == (PEER.encode(), b":N0CALL-7 :HELLO{00Az7", 2)
    bits += app.send(ack)
    app.wait_for_packet()
    bits += app.send(auto_text)
    assert read_history(app, 2) is None

    app.hear(received)
    app.close()
    app.tick(15)
    assert not app.pa_enabled
    app.advance(REPEAT_TICKS)
    app.hear(received)
    app.close()
    app.wait_for_packet()
    bits += app.send(ack)
    app.tick(15)
    assert not app.pa_enabled

    app = ReplyRadio(elf, automatic=True, delay=2, monitor=True)
    app.hear(received)
    app.close()
    app.wait_for_packet()
    bits += app.send(ack)
    app.advance(180)
    assert not app.pa_enabled
    app.wait_for_packet(ticks=24)
    bits += app.send(auto_text)

    for body, match, text in ((b"AA:HERE{5", b"ack5", b"HERE"),
                              (b"{5", b"ack5", b""),
                              (b"HELLO{5", b"ack5", b""),
                              (b"HELLO{5", b"ack5", b"BAD{5")):
        app = ReplyRadio(elf, automatic=True, text=text)
        app.hear(incoming(body))
        app.close()
        app.wait_for_packet()
        bits += app.send(reply_frame(match))
        app.tick(20)
        assert not app.pa_enabled

    negative = (
        (incoming(b"ack5"), 0x84),
        (incoming(b"rej5"), 0x84),
        (incoming(b"HELLO{ABCDEFG"), 0x84),
        (incoming(b"HELLO{1}2"), 0x84),
        (incoming(b"HELLO"), 0x84),
        (incoming(b"HELLO{5", target="N0CALL-6"), 0x84),
        (incoming(b"HELLO{5", sender=LOCAL), 0x84),
        (incoming(b"HELLO{5", sender="A\0B"), 0x84),
        (received[:-1] + bytes((received[-1] ^ 1,)), 0x84),
        (received, 1),
    )
    for packet, mask in negative:
        app = ReplyRadio(elf, filter_mask=mask)
        app.hear(packet)
        app.close()
        app.tick(20)
        app.no_pa()

    for reason in ("nor", "channel", "carrier", "usb", "ptt", "battery", "busy_key"):
        app = ReplyRadio(elf, automatic=True)
        if reason == "nor":
            app.ignore("K10_MEMORY_WriteAprsPage")
        app.hear(received)
        if reason == "carrier":
            app.advance(85)
        elif reason == "channel":
            app.select(1)
        elif reason == "usb":
            app.set_value("cdc_acm_k10_open", 1)
            app.call("APP_Update")
            app.set_value("cdc_acm_k10_open", 0)
        elif reason == "ptt":
            app.ptt(True)
            app.call("APP_Update")
            app.ptt(False)
        elif reason == "battery":
            app.default_adc = 1000
        elif reason == "busy_key":
            app.key = 13
        app.event(CLOSE)
        app.tick(20)
        app.no_pa()

    app = ReplyRadio(elf, automatic=True)
    app.hear(received)
    app.close()
    app.wait_for_packet()
    app.ptt(True)
    app.tick(8)
    assert not app.pa_enabled and not app.read_word(TIM16)
    app.ptt(False)
    app.tick(30)
    assert not app.pa_enabled

    print(f"Resident APRS replies: {bits} ACK/AA timer bits, 10 input filters, 8 conflicts, "
          "durable inbox, same channel, 30 s repeat guard and reply timing passed")


def verify_delivery(elf):
    def send_message(app):
        app.cpu.mem_write(MESSAGE_INPUT, PEER.encode() + b"\0")
        app.cpu.mem_write(MESSAGE_INPUT + 16, b"HELLO\0")
        assert app.call("K10_TX_SendMessage", MESSAGE_INPUT, MESSAGE_INPUT + 16)
        app.send(reply_frame(b"HELLO{0"))
        app.call("APP_Update")
        assert read_history(app, 2) == (PEER.encode(), b":K1XYZ-15 :HELLO{0", 2)

    def check_outbox(app, expected):
        app.set_value("gScreenToDisplay", 1)
        app.menu(0, "发件箱")
        assert expected in app.visible_text(), expected
        app.set_value("gScreenToDisplay", 0)

    app = ReplyRadio(elf)
    send_message(app)
    check_outbox(app, "待回执")
    for packet in (incoming(b"ack0", sender="K1XYZ-14"), incoming(b"ack0", target="N0CALL-6"),
                   incoming(b"ack00"), incoming(b"ack1")):
        app.hear(packet)
        app.close()
        check_outbox(app, "待回执")
    app.hear(incoming(b"ack0"))
    app.close()
    check_outbox(app, "已送达")
    assert read_history(app, 1) is None

    app = ReplyRadio(elf)
    send_message(app)
    app.hear(incoming(b"rej0"))
    app.close()
    check_outbox(app, "对方拒收")

    app = ReplyRadio(elf)
    send_message(app)
    app.advance(DELIVERY_TICKS)
    app.hear(incoming(b"ack0"))
    app.close()
    check_outbox(app, "未获回执")
    print("Resident APRS delivery: peer and SSID/number binding, ACK, REJ and late receipt passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    args = parser.parse_args()
    verify(args.elf)
    verify_delivery(args.elf)
