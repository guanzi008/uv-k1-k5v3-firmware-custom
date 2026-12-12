import {selectRadioPort, useRadio, packApp} from './radio.js?v=7';
import {installFirmware, unpackFirmware} from './firmware.js?v=4';

const get = id => document.getElementById(id);
const status = message => { get('status').textContent = message; };
const progress = get('progress');
const firmwareProgress = get('firmware-progress');
const search = get('app-search');
const choices = [];
const byId = new Map();
const publishedCapabilities = 0x0420;
const features = new Map([
  ['configProxy', [0x0020, '需要 App 共享配置接口']],
  ['beam', [0x0010, '需要 Beam 接口']],
  ['appTx', [0, '需要 App 发射接口']],
  ['vfo', [0x0400, '需要 App 切换主屏 VFO 的接口']],
]);
let radioPort, firmwarePackage, slots = [], busy = false;
let capabilities = publishedCapabilities;

function renderAvailability() {
  let count = 0, available = 0;
  for (const row of byId.values()) {
    const requirement = row.app.requires;
    const [mask, message] = features.get(requirement) ?? [0, '需要额外的固件接口'];
    row.input.disabled = Boolean(requirement) && !(capabilities & mask);
    if (row.input.disabled) row.input.checked = false;
    const note = row.input.disabled ? row.app.unavailableNote ?? message : row.app.note ??
      (row.app.dependsOn ? '安装时同时添加配套 App' : '');
    row.help.textContent = note;
    row.help.hidden = !note;
    count++;
    if (!row.input.disabled) available++;
  }
  if (count) get('catalogue-count').textContent = `${count} 个 App，${available} 个可安装。`;
}

function controls() {
  get('connect').disabled = busy;
  get('disconnect').disabled = busy || !radioPort;
  get('install').disabled = busy || !radioPort || !choices.some(row => row.input.checked);
  get('flash').disabled = busy || !firmwarePackage;
  for (const button of get('installed').querySelectorAll('button')) button.disabled = busy;
}

async function job(work) {
  if (busy) return;
  busy = true;
  controls();
  try {
    await work();
  } catch (error) {
    status(error.message);
    radioPort = undefined;
    slots = [];
    renderSlots();
  } finally {
    busy = false;
    progress.hidden = true;
    controls();
  }
}

function renderSlots() {
  const list = get('installed');
  list.replaceChildren();
  if (!radioPort) capabilities = publishedCapabilities;
  renderAvailability();
  const installed = slots.filter(entry => entry.installed);
  get('slot-capacity').textContent = slots.length
    ? `已装 ${installed.length} / ${slots.length}，空槽 ${slots.filter(entry => entry.empty).length}`
    : '可同时安装 45 个 App';
  if (!installed.length) list.textContent = radioPort ? '暂无已安装 App' : '连接设备后显示';
  for (const entry of installed) {
    const row = document.createElement('div');
    row.className = 'row';
    row.append(`${entry.slot} · ${entry.name} ${entry.version}`);
    const button = document.createElement('button');
    button.type = 'button';
    button.textContent = '删除';
    button.setAttribute('aria-label', `删除 ${entry.name}`);
    button.onclick = () => {
      if (!window.confirm(`删除槽 ${entry.slot} 的 ${entry.name}？`)) return;
      job(async () => {
        status(`正在删除 ${entry.name}`);
        slots = await useRadio(radioPort, async radio => {
          await radio.remove(entry);
          return radio.list();
        });
        renderSlots();
        status(`已删除 ${entry.name}，整槽回读通过`);
      });
    };
    row.append(button);
    list.append(row);
  }
  controls();
}

function choice(title, load, app) {
  const label = document.createElement('label');
  label.className = 'row';
  const input = document.createElement('input');
  input.type = 'checkbox';
  input.checked = !app;
  input.addEventListener('change', controls);
  const copy = document.createElement('span');
  copy.className = 'app-copy';
  copy.append(title);
  const help = document.createElement('small');
  help.className = 'muted';
  help.hidden = true;
  copy.append(help);
  label.append(input, copy);
  get('catalogue').append(label);
  const row = {input, load, app, label, title, help};
  choices.push(row);
  if (app) byId.set(app.id, row);
  controls();
}

function filterChoices() {
  const query = search.value.trim().toLowerCase();
  let visible = 0;
  for (const row of choices) {
    row.label.hidden = !row.title.toLowerCase().includes(query);
    if (!row.label.hidden) visible++;
  }
  get('app-search-empty').hidden = !query || visible !== 0;
}

search.oninput = filterChoices;

async function digestHex(bytes) {
  const digest = new Uint8Array(await crypto.subtle.digest('SHA-256', bytes));
  return Array.from(digest, b => b.toString(16).padStart(2, '0')).join('');
}

async function artifact(url, sha256, title = 'App') {
  const result = await fetch(url);
  if (!result.ok) throw new Error(`${title}下载失败`);
  const bytes = new Uint8Array(await result.arrayBuffer());
  if (await digestHex(bytes) !== sha256.toLowerCase()) throw new Error(`${title} SHA-256 校验失败`);
  return bytes;
}

for (const button of document.querySelectorAll('[data-panel]')) {
  button.onclick = () => {
    for (const other of document.querySelectorAll('[data-panel]')) {
      get(other.dataset.panel).hidden = other !== button;
      if (other === button) other.setAttribute('aria-current', 'page');
      else other.removeAttribute('aria-current');
    }
  };
}

get('connect').onclick = () => job(async () => {
  status('正在读取 App 槽位');
  radioPort = await selectRadioPort();
  await useRadio(radioPort, async radio => {
    capabilities = radio.capabilities;
    slots = await radio.list();
  });
  renderSlots();
  status('槽位已读取，USB 写频会话已结束');
});

get('disconnect').onclick = () => job(async () => {
  radioPort = undefined;
  slots = [];
  renderSlots();
  status('已取消设备选择');
});

get('flash').onclick = () => job(async () => {
  if (!firmwarePackage) return;
  const message = get('firmware-status');
  firmwareProgress.max = firmwarePackage.pages;
  firmwareProgress.value = 0;
  firmwareProgress.hidden = false;
  status('');
  try {
    message.textContent = '请选择已经进入升级模式的手台';
    await installFirmware(firmwarePackage, (done, total) => {
      firmwareProgress.value = done;
      message.textContent = `已确认 ${done} / ${total} 块，保持 USB 连接`;
    });
    message.textContent = '主固件各块已确认。手台重启后请等待显示主屏，再进入「App 管理」。';
  } catch (error) {
    firmwareProgress.hidden = true;
    message.textContent = error.name === 'NotFoundError' ? '未选择 USB 设备' : error.message;
  }
});

get('local').onchange = event => {
  for (const file of event.target.files) choice(file.name, async () => new Uint8Array(await file.arrayBuffer()));
  search.value = '';
  filterChoices();
  event.target.value = '';
};

async function planInstallation(selected) {
  const requested = new Set(selected);
  for (const row of requested) {
    for (const id of row.app?.dependsOn ?? []) {
      const dependency = byId.get(id);
      if (!dependency || dependency.input.disabled) throw new Error(`${row.title} 的配套 App 不可用`);
      if (!slots.some(slot => slot.installed && slot.name === dependency.app.title)) requested.add(dependency);
    }
  }
  const packages = [];
  for (const row of requested) {
    const bytes = await row.load();
    if (!row.app) {
      const hash = await digestHex(bytes);
      const known = choices.find(item => item.app?.sha256 === hash);
      if (known?.input.disabled) throw new Error(`${known.title} · ${known.help.textContent}`);
    }
    const app = packApp(bytes);
    if (!app.name || packages.some(other => other.name === app.name)) throw new Error('选中的 App 名称为空或重复');
    packages.push(app);
  }
  const plan = [];
  const used = new Set();
  for (const app of packages) {
    const matches = slots.filter(s => s.installed && s.name === app.name);
    if (matches.length > 1) throw new Error(`设备上有多个 ${app.name}`);
    const slot = matches[0] || slots.find(s => s.empty && !used.has(s.slot));
    if (!slot) throw new Error(`空间不足，当前有 ${slots.filter(s => s.empty).length} 个空槽`);
    used.add(slot.slot);
    plan.push({slot, app});
  }
  return plan;
}

get('install').onclick = () => job(async () => {
  const selected = choices.filter(row => row.input.checked && !row.input.disabled);
  let plan;
  try {
    plan = await planInstallation(selected);
  } catch (error) {
    status(error.message);
    return;
  }
  progress.hidden = false;
  slots = await useRadio(radioPort, async radio => {
    for (const {slot, app} of plan) {
      status(`正在安装并读回 ${app.name}`);
      progress.value = 0;
      await radio.install(slot, app, value => { progress.value = value; });
    }
    return radio.list();
  });
  for (const row of selected) row.input.checked = false;
  renderSlots();
  status(`已安装 ${plan.length} 个 App，整槽回读通过`);
});

fetch('./catalogue.json?v=7').then(response => {
  if (!response.ok) throw new Error('App 目录无法加载');
  return response.json();
}).then(catalogue => {
  for (const app of catalogue.apps)
    choice(`${app.title} ${app.version}`,
      () => artifact(`${catalogue.artifacts}${app.sha256}.app`, app.sha256, app.title), app);
  renderAvailability();
  controls();
  const source = get('catalogue-source');
  source.href = catalogue.source;
  source.hidden = false;
  filterChoices();
}).catch(error => status(error.message));

fetch('./firmware.json', {cache: 'no-store'}).then(response => response.ok ? response.json() : null).then(async firmware => {
  const link = get('firmware-download');
  const message = get('firmware-status');
  if (firmware?.url && new URL(firmware.url).protocol === 'https:') {
    link.href = firmware.url;
    if (firmware.label) link.textContent = firmware.label;
    link.hidden = false;
    get('firmware-version').textContent = firmware.sha256 ? `SHA-256 ${firmware.sha256}` : '';
    if (!navigator.serial) {
      message.textContent = '网页 USB 安装请使用支持 Web Serial 的 Chrome 或 Edge，也可以下载文件使用 CPS。';
    } else if (/^[0-9a-f]{64}$/i.test(firmware.sha256) &&
        firmware.install === `./firmware-${firmware.sha256.toLowerCase()}.cps.bin`) {
      message.textContent = '正在校验固件包';
      firmwarePackage = unpackFirmware(await artifact(firmware.install, firmware.sha256, '固件'));
      message.textContent = '固件包已校验，可安装';
      controls();
    } else {
      message.textContent = '此固件包可下载并通过官方 CPS 安装。';
    }
  } else {
    message.textContent = '当前页面尚未提供已发布的固件包。';
  }
}).catch(error => { get('firmware-status').textContent = error.message; });

renderSlots();
