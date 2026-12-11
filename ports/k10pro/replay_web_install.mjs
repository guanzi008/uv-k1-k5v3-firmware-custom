// SPDX-License-Identifier: Apache-2.0
import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
import {flashPort, unpackFirmware} from '../../pages/firmware.js';

const artifact = new Uint8Array(await readFile(process.argv[2]));
const ready = Buffer.from((await readFile('/dev/stdin', 'utf8')).trim(), 'hex');
const firmware = unpackFirmware(artifact);
const mask = Buffer.from('166c14e62e910d402135d5401303e980', 'hex');
Object.defineProperty(globalThis, 'crypto', {value: {getRandomValues(buffer) {
  buffer[0] = 0x12345678;
  return buffer;
}}});

function fakePort({readyFrame = ready, rejectBlock = -1, product = 1} = {}) {
  let source;
  const writes = [];
  const feed = bytes => {
    for (let i = 0; i < bytes.length; i += 7) source.enqueue(bytes.subarray(i, i + 7));
  };
  const port = {
    async open() {}, async close() {},
    async setSignals() {
      feed(Buffer.from('8.01.10\0'));
      feed(readyFrame);
    },
    getInfo: () => ({usbVendorId: 0x36b7, usbProductId: product}),
    readable: new ReadableStream({start(controller) { source = controller; }}),
    writable: new WritableStream({write(packet) {
      writes.push(Buffer.from(packet));
      const data = Buffer.from(packet.subarray(4, -2)).map((byte, i) => byte ^ mask[i % 16]);
      if (data.readUInt16LE() === 0x02d8) {
        feed(readyFrame);
        return;
      }
      assert.equal(data.readUInt16LE(), 0x02c1);
      const index = data.readUInt16LE(8);
      const ack = Buffer.alloc(14, 0xff);
      ack.writeUInt16LE(0x02c2, 0);
      ack.writeUInt16LE(8, 2);
      data.copy(ack, 4, 4, 10);
      ack.writeUInt16LE(index === rejectBlock ? 1 : 0, 10);
      feed(Buffer.concat([Buffer.from('abcd0c00', 'hex'), ack.map((byte, i) => byte ^ mask[i % 16]), Buffer.from('dcba', 'hex')]));
    }}),
  };
  return {port, writes};
}

const corrupt = artifact.slice();
corrupt[250] ^= 0x80;
assert.throws(() => unpackFirmware(corrupt), /CRC/);
const wrongPort = fakePort({product: 2});
await assert.rejects(flashPort(wrongPort.port, firmware, () => {}), /USB/);
assert.equal(wrongPort.writes.length, 0);
const wrongBl = Buffer.from(ready);
wrongBl.fill(0, 4, 6);
const badReady = fakePort({readyFrame: wrongBl});
await assert.rejects(flashPort(badReady.port, firmware, () => {}), /BL 8\.01\.10/);
assert.equal(badReady.writes.length, 0);
const rejected = fakePort({rejectBlock: 2});
await assert.rejects(flashPort(rejected.port, firmware, () => {}), /第 3 块未确认/);
assert.equal(rejected.writes.length, 4);

const good = fakePort();
let confirmed = 0;
await flashPort(good.port, firmware, (count, total) => {
  assert.equal(count, ++confirmed);
  assert.equal(total, firmware.pages);
});
assert.equal(confirmed, firmware.pages);
assert.equal(good.writes.length, firmware.pages + 1);
console.log(JSON.stringify(good.writes.map(frame => frame.toString('hex'))));
