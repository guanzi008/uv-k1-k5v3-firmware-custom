const SLOT_COUNT = 45;
export const SLOT_SIZE = 8192;
const CHUNK = 128;
const LIST = 0x0780;
const BEGIN = 0x0782;
const WRITE = 0x0784;
const COMMIT = 0x0786;
const REMOVE = 0x0788;
const READ = 0x078a;

const u16 = (a, at) => a[at] | a[at + 1] << 8;
const u32 = (a, at) => (u16(a, at) | u16(a, at + 2) << 16) >>> 0;
const word = n => [n & 255, n >>> 8 & 255];
const text = a => new TextDecoder().decode(a).split('\0')[0];

function ensure(ok, message) {
  if (!ok) throw new Error(message);
}

export function checksum(bytes) {
  let crc = 0xffff;
  for (const byte of bytes) {
    crc ^= byte;
    for (let bit = 0; bit < 8; bit++) crc = crc >>> 1 ^ (crc & 1 ? 0x8408 : 0);
  }
  return crc ^ 0xffff;
}

function crc32(bytes) {
  let crc = 0xffffffff;
  for (const byte of bytes) {
    crc ^= byte;
    for (let bit = 0; bit < 8; bit++) crc = crc >>> 1 ^ (crc & 1 ? 0xedb88320 : 0);
  }
  return (~crc) >>> 0;
}

export function packApp(bytes) {
  const code = u32(bytes, 8), assets = u16(bytes, 60), entry = u16(bytes, 16);
  ensure(bytes.length >= 64 && text(bytes.slice(0, 4)) === 'FAP1' && u16(bytes, 4) === 1 &&
    bytes[6] === 1 && bytes[7] > 0 && bytes[7] <= 4 && (bytes[18] & 1) &&
    code >= 2 && code <= 4096 && assets <= 3840 && bytes.length === 64 + code + assets &&
    entry % 2 === 0 && entry + 2 <= code && u32(bytes, 52) === 0x20000280, '此 .app 的格式与 K10 Pro 不兼容');
  const program = bytes.subarray(64, 64 + code);
  const resources = bytes.subarray(64 + code);
  ensure(crc32(program) === u32(bytes, 12) && (!assets || (crc32(resources) & 0xffff) === u16(bytes, 62)), 'App 的 CRC 校验失败');
  const image = new Uint8Array(SLOT_SIZE).fill(255);
  image.set(bytes.subarray(0, 64));
  image.set(program, 4096);
  image.set(resources, 256);
  return {name: text(bytes.subarray(20, 36)).trim(), image};
}

export class Link {
  constructor(port, deassertOnClose = false) {
    this.port = port;
    this.deassertOnClose = deassertOnClose;
    this.reader = port.readable.getReader();
    this.writer = port.writable.getWriter();
    this.buffer = new Uint8Array();
  }

  async fill(count) {
    while (this.buffer.length < count) {
      const {done, value} = await this.reader.read();
      ensure(!done, 'USB 已断开');
      const next = new Uint8Array(this.buffer.length + value.length);
      next.set(this.buffer);
      next.set(value, this.buffer.length);
      this.buffer = next;
    }
  }

  async readFrame(maxLength = 144) {
    for (;;) {
      await this.fill(4);
      if (this.buffer[0] === 0xab && this.buffer[1] === 0xcd) break;
      this.buffer = this.buffer.subarray(1);
    }
    const count = u16(this.buffer, 2);
    ensure(count >= 4 && count <= maxLength, '应答帧长无效');
    await this.fill(count + 8);
    const packet = this.buffer.subarray(0, count + 8);
    this.buffer = this.buffer.subarray(count + 8);
    ensure(packet[count + 6] === 0xdc && packet[count + 7] === 0xba, '应答帧尾无效');
    return packet.slice(4, count + 6);
  }

  async reply(command) {
    const body = await this.readFrame();
    const size = body.length - 2;
    ensure(size !== 36 || u16(body, 0) !== 0x6ed6 || u16(body, 2) !== 0xe634,
      '手台仍在升级模式。正常重启后再进入 App 管理。');
    ensure(u16(body, size) === 0xffff && u16(body, 0) === command + 1 &&
      u16(body, 2) + 4 === size, '设备应答格式不匹配');
    return body.subarray(4, size);
  }

  async request(command, payload, declared = payload.length, {operation = '设备命令', timeoutMs = 10000} = {}) {
    const body = Uint8Array.from([...word(command), ...word(declared), ...payload]);
    const packet = Uint8Array.from([0xab, 0xcd, ...word(body.length), ...body, ...word(checksum(body)), 0xdc, 0xba]);
    let timeout;
    try {
      return await Promise.race([
        this.writer.write(packet).then(() => this.reply(command)),
        new Promise((_, reject) => { timeout = setTimeout(() => reject(new Error(`${operation}超时`)), timeoutMs); }),
      ]);
    } catch (error) {
      await this.close();
      throw error;
    } finally {
      clearTimeout(timeout);
    }
  }

  async close() {
    if (this.closed) return;
    this.closed = true;
    await this.reader.cancel().catch(() => {});
    if (this.deassertOnClose)
      await this.port.setSignals({dataTerminalReady: false, requestToSend: false}).catch(() => {});
    this.reader.releaseLock();
    this.writer.releaseLock();
    await this.port.close().catch(() => {});
  }
}

export async function selectRadioPort() {
  ensure(navigator.serial, '请使用支持 Web Serial 的浏览器');
  return navigator.serial.requestPort({filters: [{usbVendorId: 0x36b7, usbProductId: 1}]});
}

export async function useRadio(port, work) {
  await port.open({baudRate: 38400});
  const link = new Link(port, true);
  try {
    await port.setSignals({dataTerminalReady: true, requestToSend: true});
    const challenge = crypto.getRandomValues(new Uint8Array(24));
    challenge.fill(0, 4);
    challenge.set([0x4b, 0x31, 0x30, 0x41], 20); // Workbench, distinct from the stock CPS HELLO.
    const reply = await link.request(0x02bc, challenge, 4, {operation: '正常开机握手'});
    ensure(text(reply.subarray(0, 16)) === 'K10F4', '请选择运行本项目 K10 Pro Apps 固件的手台');
    ensure(reply[16] !== 1 || reply[17] === 0, '手台的写频保护已开启，请通过原厂方式解除保护后再管理 App。');
    return await work(new Radio(link, u32(reply, 18)));
  } finally {
    await link.close();
  }
}

const operations = new Map([
  [LIST, '读取'], [BEGIN, '准备安装'], [WRITE, '传输'], [COMMIT, '提交安装'], [REMOVE, '删除'], [READ, '回读'],
]);
const failures = new Map([
  [1, '槽位不存在'], [2, 'App 文件头无效'], [3, 'App 接口版本不兼容'], [4, 'App 安装未提交'],
  [5, '请求无效或安装未完成'], [6, '写入或校验失败'], [7, 'App 装载地址不符'],
  [8, '写频保护已开启、会话已失效或槽位已被其他 App 使用'], [9, '固件缺少该 App 所需功能'],
  [11, 'App 存储区未就绪，或检测到未识别的数据'],
]);
const storageFailures = new Map([
  [1, '芯片容量为 2 MiB，没有规划中的 App 上半片'],
  [2, '芯片未通过固件的写入识别'],
  [3, '0x200000 的 App 目录已有其他数据'],
  [4, 'App 目录已识别，事务恢复或写入确认失败'],
  [5, 'App 目录为空，暂存区或目标槽未通过初始化检查'],
  [6, '后 2 MiB 初始化未完成，请重新开机并等待主屏出现'],
]);

class Radio {
  constructor(link, capabilities) {
    this.link = link;
    this.capabilities = capabilities;
  }

  async ask(command, slot, tail = []) {
    const operation = `槽 ${slot} ${operations.get(command)}`;
    const payload = [slot, ...tail];
    const result = await this.link.request(command, payload, payload.length, {
      operation, timeoutMs: command === BEGIN || command === COMMIT || command === REMOVE ? 30000 : 10000,
    });
    ensure(result.length >= 2 && result[0] === slot, `${operation}应答无效`);
    if (result[1] === 11 && result.length === 6) {
      const id = Array.from(result.subarray(3), byte => byte.toString(16).padStart(2, '0')).join(' ');
      throw new Error(`${operation}失败：${storageFailures.get(result[2]) ?? failures.get(11)}（JEDEC ${id}）`);
    }
    ensure(result[1] === 0, `${operation}失败：${failures.get(result[1]) ?? `状态 ${result[1]}`}`);
    return result.subarray(2);
  }

  async list() {
    const slots = [];
    for (let slot = 0; slot < SLOT_COUNT; slot++) {
      const header = await this.ask(LIST, slot);
      ensure(header.length === 64, '槽位头长度无效');
      const installed = text(header.slice(0, 4)) === 'FAP1';
      slots.push({slot, header, installed, empty: header.every(b => b === 255),
        name: installed ? text(header.slice(20, 36)).trim() : '',
        version: installed ? text(header.slice(36, 52)).trim() : ''});
    }
    return slots;
  }

  async verify(slot, image) {
    for (let offset = 0; offset < SLOT_SIZE; offset += CHUNK) {
      const block = await this.ask(READ, slot, word(offset));
      ensure(block.length === CHUNK && block.every((b, i) => b === image[offset + i]), `槽 ${slot} 回读与预期不同`);
    }
  }

  async install(entry, app, progress) {
    const {slot} = entry;
    if (entry.installed) {
      const first = await this.ask(READ, slot, [0, 0]);
      ensure(entry.header.every((b, i) => b === first[i]), '槽位内容发生变化，请重新读取');
      app.image.set(first.subarray(64, 96), 64);
    }
    await this.ask(BEGIN, slot);
    for (let offset = 0; offset < SLOT_SIZE; offset += CHUNK) {
      await this.ask(WRITE, slot, [...word(offset), ...app.image.subarray(offset, offset + CHUNK)]);
      progress(80 * (offset + CHUNK) / SLOT_SIZE);
    }
    await this.ask(COMMIT, slot);
    await this.verify(slot, app.image);
    progress(100);
  }

  async remove(entry) {
    const header = await this.ask(LIST, entry.slot);
    ensure(header.length === 64 && header.every((b, i) => b === entry.header[i]), '槽位内容发生变化，请重新读取');
    await this.ask(REMOVE, entry.slot);
    await this.verify(entry.slot, new Uint8Array(SLOT_SIZE).fill(255));
  }
}
