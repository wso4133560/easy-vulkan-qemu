import RFB from '/novnc/core/rfb.js';

const cadence = new URLSearchParams(location.search).get('cadence') === '1'
  ? (await import('/display-cadence.mjs')).attachCadence : null;

const byId = id => document.getElementById(id);
const library = byId('library');
const connection = byId('connection');
const log = byId('log');
const state = byId('vm-state');
const error = byId('error');
const reconnect = byId('reconnect');
const screenMessage = byId('screen-message');
const consoleState = byId('console-state');
const consolePanel = byId('console-panel');
const rfbScreen = byId('rfb-screen');
const fullscreen = byId('fullscreen');
const consoleSize = byId('console-size');
const guestResolution = byId('guest-resolution');
const guestSize = byId('guest-size');
const windowsSettings = byId('windows-settings');
const consoleHelp = byId('console-help');
const toolbar = [...document.querySelectorAll('[data-action]')];
const forceStopDialog = byId('force-stop-dialog');
let forceStopTarget;

const stateNames = {
  Stopped: '已关机', Preparing: '正在准备', Starting: '正在启动', Running: '运行中',
  Paused: '已暂停', ShuttingDown: '正在关机', Stopping: '正在强制停止', Error: '异常'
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
let consoleConnected = false;
let guestResize;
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
  if (forceStopDialog.open && (!online || vm.id !== forceStopTarget || !vm.actions.includes('force-stop'))) {
    forceStopDialog.close('cancel');
  }
  windowsSettings.hidden = vm.graphics !== 'venus';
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

function updateConsoleControls() {
  fullscreen.disabled = !consoleConnected && !isFullscreen();
  consoleSize.disabled = !consoleConnected;
  windowsSettings.disabled = !consoleConnected;
  guestSize.disabled = !consoleConnected || Boolean(guestResize);
  if (!consoleConnected) consoleHelp.hidden = true;
  const canvas = consoleConnected && rfbScreen.querySelector('canvas');
  guestResolution.hidden = !canvas;
  if (!canvas) return;
  const resolution = `${canvas.width} × ${canvas.height}`;
  guestResolution.textContent = resolution;
  if (guestResize?.value === `${canvas.width}x${canvas.height}`) {
    stopGuestResize();
    showConsoleHelp('客体分辨率已切换为 ' + resolution + '。');
  }
}

const framebufferObserver = new MutationObserver(updateConsoleControls);
framebufferObserver.observe(rfbScreen, {
  childList: true, subtree: true, attributes: true, attributeFilter: ['width', 'height']
});

function setConsoleConnected(connected) {
  consoleConnected = connected;
  if (!connected) stopGuestResize();
  updateConsoleControls();
}

function applyConsoleSize() {
  const size = consoleSize.value;
  const [width, height] = size.split('x');
  rfbScreen.style.setProperty('--view-width', height ? width + 'px' : '100%');
  rfbScreen.style.setProperty('--view-height', height ? height + 'px' : '100%');
  if (rfb) rfb.scaleViewport = size !== 'native';
}
consoleSize.addEventListener('change', applyConsoleSize);

function isFullscreen() {
  return document.fullscreenElement === consolePanel || consolePanel.classList.contains('console-expanded');
}

function syncFullscreen() {
  const expanded = isFullscreen();
  fullscreen.textContent = expanded ? '退出全屏' : '全屏';
  fullscreen.setAttribute('aria-pressed', String(expanded));
  updateConsoleControls();
}
document.addEventListener('fullscreenchange', syncFullscreen);

fullscreen.addEventListener('click', async () => {
  if (document.fullscreenElement === consolePanel) {
    await document.exitFullscreen();
  } else if (consolePanel.classList.contains('console-expanded')) {
    consolePanel.classList.remove('console-expanded');
  } else {
    try {
      await consolePanel.requestFullscreen();
    } catch {
      consolePanel.classList.add('console-expanded');
    }
  }
  syncFullscreen();
  rfb?.focus();
});

document.addEventListener('keydown', event => {
  if (event.key === 'Escape' && consolePanel.classList.contains('console-expanded')) {
    event.stopPropagation();
    event.preventDefault();
    consolePanel.classList.remove('console-expanded');
    syncFullscreen();
    fullscreen.focus();
  }
}, true);

function showConsoleHelp(text) {
  consoleHelp.textContent = text;
  consoleHelp.hidden = false;
}

function consoleUrl() {
  const url = new URL(`/api/vms/${selected}/console`, location.href);
  url.protocol = location.protocol === 'https:' ? 'wss:' : 'ws:';
  return url.href;
}

function stopGuestResize() {
  if (!guestResize) return;
  const { client, target, timeout } = guestResize;
  guestResize = undefined;
  clearTimeout(timeout);
  client.disconnect();
  target.remove();
  guestSize.disabled = !consoleConnected;
  guestSize.value = '';
}

guestSize.addEventListener('change', () => {
  const value = guestSize.value;
  if (!value || !consoleConnected || guestResize) return;
  const [width, height] = value.split('x').map(Number);
  const canvas = rfbScreen.querySelector('canvas');
  if (canvas?.width === width && canvas.height === height) {
    showConsoleHelp(`客体当前已是 ${width} × ${height}。`);
    guestSize.value = '';
    return;
  }

  // noVNC requests the exact size of its container. An off-screen connection
  // leaves the visible console and its scaling untouched while QEMU applies it.
  const target = document.createElement('div');
  target.className = 'resolution-probe';
  target.setAttribute('aria-hidden', 'true');
  target.style.width = width + 'px';
  target.style.height = height + 'px';
  document.body.append(target);
  const client = new RFB(target, consoleUrl());
  const timeout = setTimeout(() => {
    stopGuestResize();
    showConsoleHelp('客体暂未应用分辨率。请先解锁客体，或在 Windows 显示设置中切换。');
  }, 12000);
  guestResize = { client, target, timeout, value };
  guestSize.disabled = true;
  showConsoleHelp(`正在请求客体切换为 ${width} × ${height}…`);
  client.focusOnClick = false;
  client.resizeSession = true;
  client.addEventListener('disconnect', () => {
    if (guestResize?.client !== client) return;
    stopGuestResize();
    showConsoleHelp('客体分辨率请求连接已断开。');
  });
});

windowsSettings.addEventListener('click', () => {
  if (!consoleConnected || !rfb) return;
  rfb.sendKey(0xffeb, 'MetaLeft', true);
  rfb.sendKey(0x69, 'KeyI');
  rfb.sendKey(0xffeb, 'MetaLeft', false);
  rfb.focus();
  showConsoleHelp('解锁 Windows 后，在设置中选择「系统 → 显示 → 显示器分辨率」。');
});

function detachConsole() {
  const current = rfb;
  rfb = undefined;
  setConsoleConnected(false);
  current?.disconnect();
}

function attachConsole() {
  if (!vms.get(selected)?.console) return;
  detachConsole();
  setConsoleStatus('正在连接', '正在连接控制台');
  reconnect.hidden = true;
  const client = new RFB(rfbScreen, consoleUrl());
  rfb = client;
  applyConsoleSize();
  client.addEventListener('connect', () => {
    if (rfb !== client) return;
    cadence?.(client);
    setConsoleConnected(true);
    setConsoleStatus('已连接 · noVNC', '');
  });
  client.addEventListener('disconnect', () => {
    if (rfb !== client) return;
    rfb = undefined;
    setConsoleConnected(false);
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

async function performAction(id, action) {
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
}

for (const button of toolbar) {
  button.addEventListener('click', () => {
    const action = button.dataset.action;
    if (action === 'force-stop') {
      forceStopTarget = selected;
      byId('force-stop-name').textContent = vms.get(selected).name;
      forceStopDialog.returnValue = 'cancel';
      forceStopDialog.showModal();
    } else {
      void performAction(selected, action);
    }
  });
}

forceStopDialog.addEventListener('close', () => {
  const id = forceStopTarget;
  forceStopTarget = undefined;
  if (forceStopDialog.returnValue === 'confirm' && id === selected && online
      && !pending && vms.get(id)?.actions.includes('force-stop')) {
    void performAction(id, 'force-stop');
  }
});

const stream = new EventSource('/api/events');
stream.addEventListener('open', refresh);
stream.addEventListener('error', () => setOnline(false));
stream.addEventListener('agent-offline', () => setOnline(false));
stream.addEventListener('vm', event => receiveVm(JSON.parse(event.data).vm));
stream.addEventListener('log', event => addLog(JSON.parse(event.data)));
