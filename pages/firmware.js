import {Link, checksum} from './radio.js?v=4';

const VERSION_OFFSET = 0x2000;
const VERSION_SIZE = 16;
const APP_BASE = 0x08002000;
const APP_LIMIT = 0x0801ff00;
const PAGE = 256;
const READY = 0x02c0;
const WRITE = 0x02c1;
const ACK = 0x02c2;
const CONNECT = 0x02d8;
const PRODUCT = {usbVendorId: 0x36b7, usbProductId: 1};

// CPS container and command framing match the layouts in the K10 packer.
const containerMask = Uint8Array.from([
  0x47, 0x22, 0xc0, 0x52, 0x5d, 0x57, 0x48, 0x94, 0xb1, 0x60, 0x60, 0xdb, 0x6f, 0xe3, 0x4c, 0x7c,
  0xd8, 0x4a, 0xd6, 0x8b, 0x30, 0xec, 0x25, 0xe0, 0x4c, 0xd9, 0x00, 0x7f, 0xbf, 0xe3, 0x54, 0x05,
  0xe9, 0x3a, 0x97, 0x6b, 0xb0, 0x6e, 0x0c, 0xfb, 0xb1, 0x1a, 0xe2, 0xc9, 0xc1, 0x56, 0x47, 0xe9,
  0xba, 0xf1, 0x42, 0xb6, 0x67, 0x5f, 0x0f, 0x96, 0xf7, 0xc9, 0x3c, 0x84, 0x1b, 0x26, 0xe1, 0x4e,
  0x3b, 0x6f, 0x66, 0xe6, 0xa0, 0x6a, 0xb0, 0xbf, 0xc6, 0xa5, 0x70, 0x3a, 0xba, 0x18, 0x9e, 0x27,
  0x1a, 0x53, 0x5b, 0x71, 0xb1, 0x94, 0x1e, 0x18, 0xf2, 0xd6, 0x81, 0x02, 0x22, 0xfd, 0x5a, 0x28,
  0x91, 0xdb, 0xba, 0x5d, 0x64, 0xc6, 0xfe, 0x86, 0x83, 0x9c, 0x50, 0x1c, 0x73, 0x03, 0x11, 0xd6,
  0xaf, 0x30, 0xf4, 0x2c, 0x77, 0xb2, 0x7d, 0xbb, 0x3f, 0x29, 0x28, 0x57, 0x22, 0xd6, 0x92, 0x8b,
]);
const frameMask = Uint8Array.of(0x16, 0x6c, 0x14, 0xe6, 0x2e, 0x91, 0x0d, 0x40,
  0x21, 0x35, 0xd5, 0x40, 0x13, 0x03, 0xe9, 0x80);

const u16 = (data, at) => data[at] | data[at + 1] << 8;
const u32 = (data, at) => (u16(data, at) | u16(data, at + 2) << 16) >>> 0;
const word = n => [n & 255, n >>> 8 & 255];
const le32 = n => [...word(n), ...word(n >>> 16)];
const xor = (data, mask) => data.map((byte, i) => byte ^ mask[i % mask.length]);

function ensure(ok, message) {
  if (!ok) throw new Error(message);
}

function crcXmodem(data) {
  let crc = 0;
  for (const byte of data) {
    crc ^= byte << 8;
    for (let bit = 0; bit < 8; bit++) crc = (crc << 1 ^ (crc & 0x8000 ? 0x1021 : 0)) & 0xffff;
  }
  return crc;
}

export function unpackFirmware(file) {
  const size = file.length - VERSION_SIZE - 2;
  const pages = Math.ceil(size / PAGE);
  ensure(size >= VERSION_OFFSET + 4 && APP_BASE + pages * PAGE <= APP_LIMIT, 'CPS 包大小超出 K10 Pro 应用区');
  const encoded = file.subarray(0, file.length - 2);
  ensure(crcXmodem(encoded) === u16(file, encoded.length), 'CPS 包 CRC 校验失败');
  const decoded = xor(encoded, containerMask);
  const version = decoded.subarray(VERSION_OFFSET, VERSION_OFFSET + VERSION_SIZE);
  const end = version.indexOf(0);
  const name = new TextDecoder().decode(version.subarray(0, end));
  ensure(end > 5 && /^8\.01\.[\x20-\x7e]+$/.test(name) && version.subarray(end).every(byte => byte === 0),
    'CPS 包版本与中文 8.01 Bootloader 不匹配');
  const image = new Uint8Array(pages * PAGE);
  image.set(decoded.subarray(0, VERSION_OFFSET));
  image.set(decoded.subarray(VERSION_OFFSET + VERSION_SIZE), VERSION_OFFSET);
  const sp = u32(image, 0), reset = u32(image, 4);
  ensure(sp > 0x20000000 && sp <= 0x20004000 && sp % 8 === 0 &&
    reset % 2 === 1 && reset - 1 >= APP_BASE + 48 * 4 && reset - 1 < APP_BASE + size,
    'CPS 包应用向量表无效');
  return {image, version, pages};
}

function firmwareFrame(command, declared, payload) {
  const body = Uint8Array.from([...word(command), ...word(declared), ...payload]);
  const protectedBody = xor(Uint8Array.from([...body, ...word(checksum(body))]), frameMask);
  return Uint8Array.from([0xab, 0xcd, ...word(body.length), ...protectedBody, 0xdc, 0xba]);
}

function withTimeout(run, ms, message) {
  let timer;
  return Promise.race([
    run(),
    new Promise((_, reject) => { timer = setTimeout(() => reject(new Error(message)), ms); }),
  ]).finally(() => clearTimeout(timer));
}

async function readReply(link) {
  const decoded = xor(await link.readFrame(), frameMask);
  const size = decoded.length - 2;
  const body = decoded.subarray(0, size);
  const crc = u16(decoded, size);
  ensure(u16(body, 2) === size - 4 && (crc === 0xffff || crc === checksum(body)), 'Bootloader 应答校验失败');
  return {command: u16(body, 0), data: body.subarray(4)};
}

function verifyReady({command, data}) {
  const version = new TextDecoder().decode(data.subarray(16)).split('\0')[0];
  ensure(command === READY && data.length === 32 && version === '8.01.10',
    '设备未进入支持的中文 BL 8.01.10 升级模式');
}

export async function flashPort(port, firmware, progress) {
  const info = port.getInfo();
  ensure(info.usbVendorId === PRODUCT.usbVendorId && info.usbProductId === PRODUCT.usbProductId,
    '请选择 UV-K10 Pro 的机身 USB 端口');
  await port.open({baudRate: 38400});
  const link = new Link(port);
  try {
    await port.setSignals({dataTerminalReady: true, requestToSend: true});
    verifyReady(await withTimeout(() => readReply(link), 8000, '未收到升级就绪帧。关机后按住 PTT 开机，再点安装。'));

    const {image, version, pages} = firmware;
    const nonce = crypto.getRandomValues(new Uint32Array(1))[0];
    await withTimeout(() => link.writer.write(firmwareFrame(CONNECT, 24, version)), 8000, '升级连接超时');
    for (let index = 0; index < pages; index++) {
      const page = image.subarray(index * PAGE, (index + 1) * PAGE);
      const payload = [...le32(nonce), ...word(index), ...word(pages), ...word(PAGE), 0, 0, ...page];
      const message = `第 ${index + 1} 块未确认。重新进升级模式后从头安装。`;
      await withTimeout(async () => {
        await link.writer.write(firmwareFrame(WRITE, 272, payload));
        for (;;) {
          const reply = await readReply(link);
          if (reply.command === READY) {
            verifyReady(reply);
            continue;
          }
          const {data} = reply;
          ensure(reply.command === ACK && data.length === 8 && u32(data, 0) === nonce &&
            u16(data, 4) === index && u16(data, 6) === 0, message);
          break;
        }
      }, index === 0 ? 20000 : 8000, message);
      progress(index + 1, pages);
    }
  } finally {
    await link.close();
  }
}

export async function installFirmware(firmware, progress) {
  ensure(navigator.serial, 'USB 安装需要支持 Web Serial 的浏览器');
  const port = await navigator.serial.requestPort({filters: [PRODUCT]});
  return flashPort(port, firmware, progress);
}
