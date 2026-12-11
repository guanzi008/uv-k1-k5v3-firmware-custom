import {connect, packApp} from './radio.js';

const get = id => document.getElementById(id);
const status = message => { get('status').textContent = message; };
const progress = get('progress');
const choices = [];
let radio, slots = [], busy = false;

function controls() {
  get('connect').disabled = busy || !!radio;
  get('disconnect').disabled = busy || !radio;
  get('install').disabled = busy || !radio || !choices.some(row => row.input.checked);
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
    if (radio) await radio.close();
    radio = undefined;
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
  if (!installed.length) list.textContent = radio ? '暂无已安装 App' : '连接设备后显示';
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
        await radio.remove(entry);
        slots = await radio.list();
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

async function artifact(url, sha256) {
  const result = await fetch(url);
  if (!result.ok) throw new Error('App 下载失败');
  const bytes = new Uint8Array(await result.arrayBuffer());
  const digest = new Uint8Array(await crypto.subtle.digest('SHA-256', bytes));
  const hex = Array.from(digest, b => b.toString(16).padStart(2, '0')).join('');
  if (hex !== sha256) throw new Error('App SHA-256 校验失败');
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
  radio = await connect();
  slots = await radio.list();
  renderSlots();
  status('设备已连接');
});

get('disconnect').onclick = () => job(async () => {
  await radio.close();
  radio = undefined;
  slots = [];
  renderSlots();
  status('设备已断开');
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
  for (const {slot, app} of plan) {
    status(`正在安装并读回 ${app.name}`);
    progress.value = 0;
    await radio.install(slot, app, value => { progress.value = value; });
  }
  for (const row of selected) row.input.checked = false;
  slots = await radio.list();
  renderSlots();
  status(`已安装 ${plan.length} 个 App，整槽回读通过`);
});

fetch('./catalogue.json').then(response => {
  if (!response.ok) throw new Error('App 目录无法加载');
  return response.json();
}).then(catalogue => {
  for (const app of catalogue.apps) choice(`${app.title} ${app.version}`, () => artifact(`${catalogue.artifacts}${app.sha256}.app`, app.sha256));
}).catch(error => status(error.message));

fetch('./firmware.json').then(response => response.ok ? response.json() : null).then(firmware => {
  const link = get('firmware-download');
  if (firmware?.url && new URL(firmware.url).protocol === 'https:') {
    link.href = firmware.url;
    if (firmware.label) link.textContent = firmware.label;
    link.hidden = false;
    get('firmware-version').textContent = firmware.sha256 ? `SHA-256 ${firmware.sha256}` : '';
  } else {
    get('firmware-version').textContent = '当前页面尚未提供已发布的固件包。';
  }
}).catch(() => { get('firmware-version').textContent = '固件包目录无法加载。'; });

renderSlots();
