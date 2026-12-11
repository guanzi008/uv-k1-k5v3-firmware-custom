// SPDX-License-Identifier: Apache-2.0
import assert from 'node:assert/strict';
import {useRadio} from '../../pages/radio.js';

function mockPort({protectedRadio = false, storageError = false} = {}) {
  let reader;
  const events = [];
  const port = {
    readable: new ReadableStream({start(controller) { reader = controller; }}),
    writable: new WritableStream({write(request) {
      const id = request[4] | request[5] << 8;
      const payload = id === 0x02bc ? new Uint8Array(52) : new Uint8Array(storageError ? 2 : 66).fill(255);
      if (id === 0x02bc) {
        assert.equal(new TextDecoder().decode(request.subarray(28, 32)), 'K10A');
        payload.set(new TextEncoder().encode('K10F4'));
        payload[16] = 1;
        payload[17] = Number(protectedRadio);
      } else {
        assert.equal(id, 0x0780);
        payload.set([request[8], storageError ? 11 : 0]);
      }
      reader.enqueue(Uint8Array.of(0xab, 0xcd, payload.length + 4, 0, (id + 1) & 255, id >> 8,
        payload.length, 0, ...payload, 255, 255, 0xdc, 0xba));
      events.push(id);
    }}),
    async open() { events.push('open'); },
    async setSignals({dataTerminalReady}) { events.push(dataTerminalReady); },
    async close() { events.push('close'); },
  };
  return {port, events};
}

const good = mockPort();
assert.equal((await useRadio(good.port, radio => radio.list())).length, 45);
assert.deepEqual(good.events.slice(-2), [false, 'close']);
const locked = mockPort({protectedRadio: true});
await assert.rejects(useRadio(locked.port, radio => radio.list()), /写频保护/);
assert.deepEqual(locked.events, ['open', true, 0x02bc, false, 'close']);
const storage = mockPort({storageError: true});
await assert.rejects(useRadio(storage.port, radio => radio.list()), /存储区未就绪/);
assert.deepEqual(storage.events, ['open', true, 0x02bc, 0x0780, false, 'close']);
console.log('Workbench USB released DTR after reading slots and after both failure paths');
