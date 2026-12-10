import RFB from '/novnc/core/rfb.js';

const byId = id => document.getElementById(id);
const library = byId('library');
const connection = byId('connection');
const log = byId('log');
const state = byId('vm-state');
const error = byId('error');
const reconnect = byId('reconnect');
const screenMessage = byId('screen-message');
const consoleState = byId('console-state');
const toolbar = [...document.querySelectorAll('[data-action]')];

const stateNames = {
  Stopped: '已关机', Preparing: '正在准备', Starting: '正在启动', Running: '运行中',
  Paused: '已暂停', ShuttingDown: '正在关机', Error: '异常'
};
const graphicNames = {
  venus: 'VirtIO GPU · Venus / WDDM', installDisplay: '标准 VGA · 安装模式',
  vulkan: 'VirtIO GPU · Vulkan', standard: '标准 VGA'
};
const vms = new Map();
const rows = new Map();
let selected;
let online = false;
let pending = false;
let actionError = '';
let rfb;
let consoleReady = false;
let logSequence = -1;
let pendingLogs = [];
let logRequest = 0;

async function request(path, options) {
  const response = await fetch(path, options);
  const result = await response.json();
  if (!response.ok) throw new Error(result.error);
  return result;
}

function updateRow(vm) {
  let row = rows.get(vm.id);
  if (!row) {
    row = document.createElement('button');
    row.type = 'button';
    row.className = 'vm-row';
    row.append(document.createElement('strong'), document.createElement('span'));
    row.addEventListener('click', () => selectVm(vm.id));
    rows.set(vm.id, row);
    library.append(row);
  }
  row.firstChild.textContent = vm.name;
  row.lastChild.textContent = stateNames[vm.state];
  row.setAttribute('aria-current', String(vm.id === selected));
}

function render() {
  const vm = vms.get(selected);
  byId('empty').hidden = Boolean(vm);
  byId('machine').hidden = !vm;
  if (!vm) return;
  byId('vm-name').textContent = vm.name;
  byId('vm-detail').textContent = `${vm.cpuCount} vCPU · ${vm.memoryMiB} MiB · ${graphicNames[vm.graphics]}`;
  state.textContent = stateNames[vm.state];
  state.dataset.state = vm.state;
  for (const button of toolbar) {
    button.disabled = !online || pending || !vm.actions.includes(button.dataset.action);
  }
  error.textContent = actionError || vm.error;
  error.hidden = !error.textContent;
  if (!vm.console) {
    if (rfb) detachConsole();
    consoleReady = false;
    setConsoleStatus('控制台尚未就绪', '启动虚拟机后显示客体画面');
    reconnect.hidden = true;
  } else if (!consoleReady) {
    consoleReady = true;
    attachConsole();
  }
}

function setConsoleStatus(status, message) {
  consoleState.textContent = status;
  screenMessage.textContent = message;
  screenMessage.hidden = !message;
}

function detachConsole() {
  const current = rfb;
  rfb = undefined;
  current?.disconnect();
}

function attachConsole() {
  if (!vms.get(selected)?.console) return;
  detachConsole();
  setConsoleStatus('正在连接', '正在连接控制台');
  reconnect.hidden = true;
  const url = new URL(`/api/vms/${selected}/console`, location.href);
  url.protocol = location.protocol === 'https:' ? 'wss:' : 'ws:';
  const client = new RFB(byId('rfb-screen'), url.href);
  rfb = client;
  client.scaleViewport = true;
  client.addEventListener('connect', () => {
    if (rfb === client) setConsoleStatus('已连接 · noVNC', '');
  });
  client.addEventListener('disconnect', () => {
    if (rfb !== client) return;
    rfb = undefined;
    setConsoleStatus('已断开', '控制台连接已断开');
    reconnect.hidden = !vms.get(selected)?.console;
  });
}
reconnect.addEventListener('click', attachConsole);

function writeLog(text, reset = false) {
  log.textContent = (reset ? text : log.textContent + text).slice(-256 * 1024);
  if (byId('follow').checked) log.scrollTop = log.scrollHeight;
}

function addLog(message) {
  if (message.vmId !== selected) return;
  if (logSequence < 0) {
    pendingLogs.push(message);
    if (pendingLogs.length > 256) pendingLogs.shift();
  } else if (message.seq > logSequence) {
    logSequence = message.seq;
    writeLog(message.text, message.reset);
  }
}

async function refreshLog(id) {
  const generation = ++logRequest;
  logSequence = -1;
  pendingLogs = [];
  try {
    const result = await request(`/api/vms/${id}/log`);
    if (logRequest !== generation || selected !== id) return;
    writeLog(result.text, true);
    logSequence = result.seq;
    for (const message of pendingLogs) addLog(message);
    pendingLogs = [];
  } catch (reason) {
    if (logRequest === generation) writeLog(reason.message, true);
  }
}

function selectVm(id) {
  if (id === selected) return;
  selected = id;
  pending = false;
  actionError = '';
  detachConsole();
  consoleReady = false;
  writeLog('', true);
  for (const vm of vms.values()) updateRow(vm);
  render();
  void refreshLog(id);
}

function receiveVm(vm) {
  vms.set(vm.id, vm);
  updateRow(vm);
  if (vm.id === selected) render();
}

async function refresh() {
  try {
    const items = await request('/api/vms');
    for (const vm of items) receiveVm(vm);
    if (selected) void refreshLog(selected);
    else if (items.length) selectVm(items[0].id);
    else byId('empty').textContent = '配置库中没有虚拟机';
    setOnline(true);
  } catch (reason) {
    setOnline(false);
    byId('empty').textContent = reason.message;
  }
}

function setOnline(value) {
  online = value;
  connection.dataset.online = String(value);
  connection.textContent = value ? '宿主已连接' : '宿主连接中断';
  render();
}

for (const button of toolbar) {
  button.addEventListener('click', async () => {
    const id = selected;
    const action = button.dataset.action;
    pending = true;
    actionError = '';
    render();
    try {
      await request(`/api/vms/${id}/actions/${action}`, { method: 'POST' });
    } catch (reason) {
      if (selected === id) actionError = reason.message;
    } finally {
      if (selected === id) {
        pending = false;
        render();
      }
    }
  });
}

const stream = new EventSource('/api/events');
stream.addEventListener('open', refresh);
stream.addEventListener('error', () => setOnline(false));
stream.addEventListener('agent-offline', () => setOnline(false));
stream.addEventListener('vm', event => receiveVm(JSON.parse(event.data).vm));
stream.addEventListener('log', event => addLog(JSON.parse(event.data)));
