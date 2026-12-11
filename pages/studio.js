import {selectRadioPort, useRadio, packApp} from './radio.js?v=5';
import {installFirmware, unpackFirmware} from './firmware.js?v=4';

const get = id => document.getElementById(id);
const status = message => { get('status').textContent = message; };
const progress = get('progress');
const firmwareProgress = get('firmware-progress');
const choices = [];
let radioPort, firmwarePackage, slots = [], busy = false;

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
  const installed = slots.filter(entry => entry.installed);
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

function choice(title, load, selected = false) {
  const label = document.createElement('label');
  label.className = 'row';
  const input = document.createElement('input');
  input.type = 'checkbox';
  input.checked = selected;
  input.addEventListener('change', controls);
  label.append(input, title);
  get('catalogue').append(label);
  choices.push({input, load});
  controls();
}

async function artifact(url, sha256, title = 'App') {
  const result = await fetch(url);
  if (!result.ok) throw new Error(`${title}下载失败`);
  const bytes = new Uint8Array(await result.arrayBuffer());
  const digest = new Uint8Array(await crypto.subtle.digest('SHA-256', bytes));
  const hex = Array.from(digest, b => b.toString(16).padStart(2, '0')).join('');
  if (hex !== sha256.toLowerCase()) throw new Error(`${title} SHA-256 校验失败`);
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
  slots = await useRadio(radioPort, radio => radio.list());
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
  for (const file of event.target.files) choice(file.name, async () => new Uint8Array(await file.arrayBuffer()), true);
  event.target.value = '';
};

get('install').onclick = () => job(async () => {
  const selected = choices.filter(row => row.input.checked);
  const packages = [];
  for (const row of selected) {
    const app = packApp(await row.load());
    if (!app.name || packages.some(other => other.name === app.name)) throw new Error('选中的 App 名称为空或重复');
    packages.push(app);
  }
  const plan = [];
  const used = new Set();
  for (const app of packages) {
    const matches = slots.filter(s => s.installed && s.name === app.name);
    if (matches.length > 1) throw new Error(`设备上有多个 ${app.name}`);
    const slot = matches[0] || slots.find(s => s.empty && !used.has(s.slot));
    if (!slot) throw new Error('App 槽已满');
    used.add(slot.slot);
    plan.push({slot, app});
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

fetch('./catalogue.json').then(response => {
  if (!response.ok) throw new Error('App 目录无法加载');
  return response.json();
}).then(catalogue => {
  for (const app of catalogue.apps) choice(`${app.title} ${app.version}`, () => artifact(`${catalogue.artifacts}${app.sha256}.app`, app.sha256));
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
