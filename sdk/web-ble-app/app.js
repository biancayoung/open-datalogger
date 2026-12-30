import { attachFeatures } from '../protocol/features.js';
import { SERVICE, RX_CHARACTERISTIC, TX_CHARACTERISTIC, decodeSample, decodeControl,
  CONTROL_ITEM, POWER_MODE, PERIPHERAL, CONTROL_SUPPORT, CHARGE_LABEL, GROVE_LABEL, demoControlState } from '../protocol/olp.js';
import { OlpClient } from '../protocol/client.js';

const $ = id => document.getElementById(id);
const bluetooth = globalThis.openLoggerBluetooth || navigator.bluetooth;
let client;
let device;
let tx;
let demoTimer;
let demoIndex = 0;
let connectionMode = null;
let toastTimer;
let pendingPower = null;
const peripheralSwitches = { peripheralSD: PERIPHERAL.sd, peripheralUart: PERIPHERAL.groveUart, peripheralLora: PERIPHERAL.lora };
const railSwitches = { peripheral3v3: [PERIPHERAL.device3v3, CONTROL_ITEM.device3v3], peripheral5v: [PERIPHERAL.boost5v, CONTROL_ITEM.boost5v] };
let controlPending = false;
let controlState = emptyControl();
let connectionPending = false;
let configPending = false;
let configDirty = false;
let controlPollTimer;
let controlPollPending = false;
let controlPollErrorLogged = false;
let syncLocked = false;

const bindFeatures = attachFeatures({
  control: () => controlState,
  renderControl: state => { controlState = state; updateControlView(); },
  busy: () => configPending || controlPending || connectionPending,
  setSyncLock: locked => {
    if (syncLocked === locked) return;
    syncLocked = locked;
    if (locked) {
      pendingPower = null;
      $('powerDialog').close();
      $('grove5vDialog').close();
    }
    updateControlView();
  },
  log, toast,
});

function updateThemeLabel() {
  const dark = document.documentElement.dataset.theme === 'dark' ||
    (!document.documentElement.dataset.theme && matchMedia('(prefers-color-scheme: dark)').matches);
  $('theme').textContent = dark ? '浅色模式' : '深色模式';
  $('theme').setAttribute('aria-label', dark ? '切换浅色模式' : '切换深色模式');
}

function updateActionStates() {
  const connected = connectionMode !== null;
  $('connectButton').disabled = connectionPending || connected || !bluetooth;
  $('reconnectButton').disabled = connectionPending || connected || !bluetooth?.getDevices;
  $('demoButton').disabled = connectionPending;
  $('disconnectButton').disabled = connectionPending;
  $('saveButton').disabled = !client || connectionPending || configPending || !configDirty;
  $('readButton').disabled = !client || configPending || connectionPending;
  for (const input of document.querySelectorAll('#configForm input')) input.disabled = configPending;
  if (!client) $('profileStatus').textContent = connectionMode === 'demo' ?
    '演示模式只影响本地界面，不会写入设备。' : configDirty ? '有未写入的设置。连接设备后才能保存。' : '连接设备后读取配置。';
}

function emptyControl() {
  return { powerMode: 0, groveVoltage: 0, groveRail: 0, batteryPercent: null, batteryMv: 0,
    chargeState: 0, chrgStaHigh: null, chargeDoneHigh: null, peripherals: 0, supportMask: 0 };
}
function log(message, error = false) {
  const line = document.createElement('span');
  line.className = `log-line${error ? ' error' : ''}`;
  const stamp = document.createElement('span');
  stamp.className = 'log-time';
  stamp.textContent = new Date().toLocaleTimeString();
  line.append(stamp, document.createTextNode(message));
  $('log').append(line);
  while ($('log').children.length > 200) $('log').firstElementChild.remove();
  $('log').scrollTop = $('log').scrollHeight;
}
function toast(message) {
  clearTimeout(toastTimer);
  $('toast').textContent = message;
  $('toast').hidden = false;
  toastTimer = setTimeout(() => { $('toast').hidden = true; }, 3500);
}
function connected(mode, name) {
  clearInterval(demoTimer);
  demoTimer = null;
  connectionMode = mode;
  $('connectionStatus').textContent = mode === 'demo' ? '演示模式' : `已连接 · ${name}`;
  $('connectionStatus').className = `status${mode === 'demo' ? ' warn' : ''}`;
  $('connectionHint').textContent = mode === 'demo' ? '仅本地预览' : 'BLE 已连接';
  $('connectButton').hidden = true;
  $('reconnectButton').hidden = true;
  $('demoButton').hidden = true;
  $('disconnectButton').hidden = false;
  $('sampleMode').textContent = mode === 'demo' ? '明确标记的演示数据' : '设备数据';
  updateActionStates();
}
function onNotification(event) {
  if (event.target !== tx || !client) return;
  const value = event.target.value;
  client.decoder.push(new Uint8Array(value.buffer, value.byteOffset, value.byteLength));
}
function onLinkLost(event) {
  if (event.target !== device) return;
  disconnected();
  log('蓝牙连接已断开，可重新连接上次设备');
}
function disconnected() {
  bindFeatures(null);
  clearInterval(controlPollTimer);
  controlPollTimer = undefined;
  clearInterval(demoTimer);
  demoTimer = null;
  connectionMode = null;
  $('grove5vDialog').close();
  tx?.removeEventListener('characteristicvaluechanged', onNotification);
  device?.removeEventListener('gattserverdisconnected', onLinkLost);
  if (device?.gatt?.connected) device.gatt.disconnect();
  client?.cancel();
  client = null;
  device = null;
  tx = null;
  controlState = emptyControl();
  configPending = false;
  if (!connectionPending) configDirty = false;
  updateControlView();
  $('connectionStatus').textContent = '未连接';
  $('connectionStatus').className = 'status offline';
  $('connectionHint').textContent = '等待连接';
  $('connectButton').hidden = false;
  $('reconnectButton').hidden = false;
  $('demoButton').hidden = false;
  $('disconnectButton').hidden = true;
  $('sampleMode').textContent = '等待设备';
  $('environmentState').textContent = '未接入';
  $('environmentState').className = 'tag';
  $('sampleMeta').textContent = '连接后自动读取最新采样；不会将未接入的传感器显示为正常。';
  updateSample({ sequence: 0, uptime: 0, available: 0, temperature: 0, humidity: 0, vision: 0, sound: 0, batteryMv: 0, batteryPercent: null });
  updateActionStates();
}
function updateSample(sample) {
  const present = sample.available & 1;
  $('temperature').innerHTML = `${present ? sample.temperature.toFixed(1) : '—'}<span class="metric-unit">°C</span>`;
  $('humidity').innerHTML = `${present ? sample.humidity.toFixed(1) : '—'}<span class="metric-unit">%RH</span>`;
  const batteryPercent = sample.batteryMv && sample.batteryPercent != null ? sample.batteryPercent : '—';
  $('batteryPercent').innerHTML = `${batteryPercent}<span class="metric-unit">%</span>`;
  $('environmentState').textContent = present ? (connectionMode === 'demo' ? '演示数据' : '已接入') : '未接入';
  $('environmentState').className = `tag${present ? ' active' : ''}`;
  $('sampleMeta').textContent = connectionMode ?
    `采样序号 ${sample.sequence} · 运行时间 ${(sample.uptime / 1000).toFixed(1)} 秒 · 视觉 ${sample.vision} 帧 / 声音 ${sample.sound} 条事件` :
    '连接后自动读取最新采样；不会将未接入的传感器显示为正常。';
}
function fillConfig(config) {
  configDirty = false;
  $('deviceName').value = config.name;
  $('sampleSeconds').value = config.sampleMs / 1000;
  $('liveMs').value = config.liveMs;
  $('logging').checked = config.logging;
  $('demo').checked = config.demo;
  updateActionStates();
}
function readConfigForm() {
  return { name: $('deviceName').value.trim(), sampleMs: Number($('sampleSeconds').value) * 1000,
    liveMs: Number($('liveMs').value), logging: $('logging').checked, demo: $('demo').checked };
}
function profileKey() {
  return `ol-config-${device?.id || device?.name || 'unknown'}`;
}
function loadProfile() {
  try { return JSON.parse(localStorage.getItem(profileKey())); } catch { return null; }
}
function saveProfile(config) {
  try { localStorage.setItem(profileKey(), JSON.stringify(config)); } catch {}
}
async function pollControlState() {
  const activeClient = client;

  if (!activeClient || connectionMode !== 'ble' || controlPending || configPending ||
      connectionPending || controlPollPending) return;
  controlPollPending = true;
  try {
    const nextState = await activeClient.control();

    if (client !== activeClient || connectionMode !== 'ble' || controlPending) return;
    controlState = nextState;
    controlPollErrorLogged = false;
    updateControlView();
  } catch (error) {
    if (client === activeClient && connectionMode === 'ble' && !controlPollErrorLogged) {
      log(`控制状态自动刷新失败：${error.message}`, true);
      controlPollErrorLogged = true;
    }
  } finally {
    controlPollPending = false;
  }
}
function startControlPolling() {
  clearInterval(controlPollTimer);
  controlPollTimer = setInterval(pollControlState, 500);
}
const modeNames = ['活动模式', '低功耗', '超低功耗'];
function supported(bit) {
  return connectionMode === 'demo' || !!(controlState.supportMask & bit);
}
function renderPeripheralControls(connected, busy) {
  const railsSupported = connected && supported(CONTROL_SUPPORT.carrierRails);
  const boostOn = !railsSupported || !!(controlState.peripherals & PERIPHERAL.boost5v);
  const device3v3On = !railsSupported || !!(controlState.peripherals & PERIPHERAL.device3v3);
  for (const radio of document.querySelectorAll('input[name="groveVoltage"]')) {
    const is5v = radio.value === '2';
    radio.checked = connected && Number(radio.value) === controlState.groveVoltage;
    radio.disabled = !connected || busy || !supported(CONTROL_SUPPORT.groveVoltage) ||
      (is5v ? !boostOn || !supported(CONTROL_SUPPORT.grove5v) : !device3v3On);
  }
  $('groveState').textContent = controlState.groveRail ? `供电档 ${GROVE_LABEL[controlState.groveRail]}` :
    railsSupported ? '供电关闭' : '供电档未知';
  for (const [id, bit] of Object.entries(peripheralSwitches)) {
    $(id).checked = !!(controlState.peripherals & bit);
    $(id).disabled = !connected || busy || !supported(CONTROL_SUPPORT.peripherals) ||
      (bit === PERIPHERAL.lora ? !boostOn : !device3v3On);
  }
  for (const [id, [bit]] of Object.entries(railSwitches)) {
    $(id).checked = railsSupported && !!(controlState.peripherals & bit);
    $(id).disabled = !railsSupported || busy || (bit === PERIPHERAL.device3v3 && !boostOn);
  }
}

function updateControlView() {
  const state = controlState;
  const hasConnection = connectionMode !== null;
  $('powerModeLabel').textContent = modeNames[state.powerMode] || '未知';
  $('batteryVoltage').innerHTML = `${state.batteryMv ? (state.batteryMv / 1000).toFixed(2) : '—'}<span class="metric-unit">V</span>`;
  $('batteryPercent').innerHTML = `${state.batteryPercent == null ? '—' : state.batteryPercent}<span class="metric-unit">%</span>`;
  $('chargeState').textContent = CHARGE_LABEL[state.chargeState] || '未知';
  $('chargePins').textContent = state.chrgStaHigh == null ? 'CN3165 状态脚等待读取' :
    `CN3165 CHRG_STA ${state.chrgStaHigh ? '高' : '低'} · CHRG_DONE ${state.chargeDoneHigh ? '高' : '低'} · 状态每 0.5 秒刷新`;
  const sdEnabled = !!(state.peripherals & PERIPHERAL.sd);
  $('storageState').textContent = hasConnection ? sdEnabled ? '供电已启用' : '已关闭' : '未知';
  $('storageState').className = `tag${hasConnection && sdEnabled ? ' active' : ''}`;
  const locked = controlPending || syncLocked;
  renderPeripheralControls(hasConnection, locked);
  $('modeActive').disabled = !hasConnection || locked || !supported(CONTROL_SUPPORT.powerMode) || state.powerMode === POWER_MODE.active;
  $('modeLow').disabled = !hasConnection || locked || !supported(CONTROL_SUPPORT.powerMode) || state.powerMode === POWER_MODE.low;
  $('modeUltra').disabled = !hasConnection || locked || !supported(CONTROL_SUPPORT.ultraLow) || state.powerMode === POWER_MODE.ultraLow;
  for (const button of document.querySelectorAll('[data-power]')) button.setAttribute('aria-pressed', String(Number(button.dataset.power) === state.powerMode));
  if (!hasConnection) {
    $('controlSupport').textContent = '连接设备后读取可用控制项；未验证的硬件操作会保持禁用。';
  } else if (!state.supportMask) {
    $('controlSupport').textContent = '设备报告没有已启用的硬件控制。需要先完成引脚、电源极性和低功耗唤醒验证。';
  } else {
    $('controlSupport').textContent = connectionMode === 'demo' ? '当前为本地控制面板演示，不会改变真实硬件。' : 'SD、Grove UART、LoRa 为独立使能。低/超低功耗为软件降载，蓝牙保持可唤醒。';
  }
  if (syncLocked) $('controlSupport').textContent = '同步期间暂停手动电源和低功耗操作。';
  updateActionStates();
}
async function applyControl(item, value) {
  if (syncLocked) return;
  if (!connectionMode || controlPending) { toast(connectionMode ? '控制请求处理中' : '请先连接设备或进入演示'); return; }
  controlPending = true;
  updateControlView();
  try {
    if (connectionMode === 'demo') {
      controlState = demoControlState(controlState, item, value);
      log(`演示控制: ${item === CONTROL_ITEM.powerMode ? modeNames[value] : item === CONTROL_ITEM.groveVoltage ? GROVE_LABEL[value] : '外设状态已更新'}`);
    } else {
      controlState = await client.setControl(item, value);
      log(item === CONTROL_ITEM.groveVoltage ? GROVE_LABEL[value] : '设备控制状态已更新');
    }
    updateControlView();
  } catch (error) {
    if (client && connectionMode === 'ble') {
      try {
        controlState = await client.control();
      } catch {}
    }
    toast(error.message); log(error.message, true);
  } finally {
    controlPending = false;
    updateControlView();
  }
}
function requestPowerMode(mode) {
  if (!connectionMode || controlPending || syncLocked) return;
  if (mode === POWER_MODE.active) { applyControl(CONTROL_ITEM.powerMode, mode); return; }
  if (!supported(mode === POWER_MODE.ultraLow ? CONTROL_SUPPORT.ultraLow : CONTROL_SUPPORT.powerMode)) return;
  pendingPower = mode;
  $('powerDialogText').textContent = mode === POWER_MODE.ultraLow ?
    '设备将暂停实时采集、常规采样和 SD 轮询；蓝牙保持可唤醒，可随时切回活动模式。' :
    '设备将暂停实时 IMU/MIC 采集，采样日志继续，蓝牙保持可唤醒。';
  $('powerDialog').showModal();
}
for (const button of document.querySelectorAll('[data-power]')) button.addEventListener('click', () => requestPowerMode(Number(button.dataset.power)));
$('cancelPower').addEventListener('click', () => { pendingPower = null; $('powerDialog').close(); });
$('confirmPower').addEventListener('click', () => {
  const mode = pendingPower;
  pendingPower = null;
  $('powerDialog').close();
  if (mode !== null) applyControl(CONTROL_ITEM.powerMode, mode);
});
$('groveVoltage').addEventListener('change', event => {
  const target = Number(event.target.value);
  if (target === 2) {
    updateControlView();
    $('grove5vDialog').showModal();
  } else if (target === 1) {
    applyControl(CONTROL_ITEM.groveVoltage, 1);
  }
});
$('cancelGrove5v').addEventListener('click', () => $('grove5vDialog').close());
$('confirmGrove5v').addEventListener('click', () => {
  $('grove5vDialog').close();
  if (supported(CONTROL_SUPPORT.grove5v) && !$('groveVoltage').querySelector('[value="2"]').disabled) {
    applyControl(CONTROL_ITEM.groveVoltage, 2);
  }
});
for (const [id, bit] of Object.entries(peripheralSwitches)) {
  $(id).addEventListener('change', event => {
    if (supported(CONTROL_SUPPORT.carrierRails)) {
      applyControl(CONTROL_ITEM.peripherals, (bit << 8) | (event.target.checked ? bit : 0));
      return;
    }
    const mask = controlState.peripherals & (PERIPHERAL.sd | PERIPHERAL.groveI2c | PERIPHERAL.groveUart | PERIPHERAL.lora);
    applyControl(CONTROL_ITEM.peripherals, event.target.checked ? mask | bit : mask & ~bit);
  });
}
for (const [id, [, item]] of Object.entries(railSwitches)) {
  $(id).addEventListener('change', event => applyControl(item, Number(event.target.checked)));
}

function isPairingError(error) {
  return /\bpin\b|passkey|authentication|pairing|not paired|密钥|配对|通行码|认证失败/i.test(error.message);
}

function showConnectionError(error) {
  disconnected();
  log(error.message, true);
  if (isPairingError(error)) {
    $('connectionHint').textContent = '配对失败';
    const hint = '记录器无需输入 PIN。请在手机蓝牙设置中取消这台记录器的配对，再回到本页搜索连接。若重新配对仍失败，按住 USER 键在系统中配对一次，等断开后松手重试。';
    log(hint, true);
    toast(hint);
    return;
  }
  toast(error.message);
}

async function connectSelected(selected, reconnecting = false) {
  try {
    await openConnection(selected, reconnecting);
  } catch (error) {
    // A link can drop before notifications are enabled. Retry initialization
    // once, using the device the user selected and only read requests.
    if (error.name !== 'NetworkError' || isPairingError(error) || connectionMode) throw error;
    disconnected();
    log(`蓝牙连接中断，稍后重试一次（${error.message}）`);
    $('connectionHint').textContent = '正在重试连接…';
    await new Promise(resolve => setTimeout(resolve, 1500));
    await openConnection(selected, reconnecting);
  }
}

async function openConnection(selected, reconnecting) {
  device = selected;
  $('connectionHint').textContent = '正在建立连接…';
  selected.addEventListener('gattserverdisconnected', onLinkLost);
  const server = await selected.gatt.connect();
  const service = await server.getPrimaryService(SERVICE);
  const rx = await service.getCharacteristic(RX_CHARACTERISTIC);
  tx = await service.getCharacteristic(TX_CHARACTERISTIC);
  let writes = Promise.resolve();
  const session = new OlpClient({
    write: frame => {
      const result = writes.then(() => rx.writeValueWithResponse(frame));
      writes = result.catch(() => {});
      return result;
    },
    onLog: line => log(line),
  });
  session.onEvent = frame => {
    if (frame.type === 0x85 && connectionMode === 'ble') updateSample(decodeSample(frame.payload));
  };
  client = session;
  tx.addEventListener('characteristicvaluechanged', onNotification);
  await tx.startNotifications();
  $('connectionHint').textContent = '正在读取设备状态…';
  const config = await session.config();
  const sample = await session.sample();
  const control = await session.control();
  if (client !== session || !server.connected) throw new Error('读取状态时蓝牙已断开');
  controlState = control;
  connected('ble', selected.name || 'OPen_Data_Logger_main');
  try {
    if (selected.id) localStorage.setItem('ol-last-device-id', selected.id);
    localStorage.setItem('ol-last-device', selected.name || 'OPen_Data_Logger_main');
  } catch {}
  log('BLE 已连接，已读取设备状态');
  if (configDirty) {
    $('profileStatus').textContent = '连接前修改的设置已保留；点击“写入设备配置”后下发。';
  } else {
    const preset = loadProfile();
    fillConfig(preset || config);
    $('profileStatus').textContent = preset ? '已载入这台设备的本机预设；点击“写入设备配置”才会下发。' : '当前显示设备返回的配置。';
  }
  updateSample(sample);
  updateControlView();
  bindFeatures(session);
  startControlPolling();
  if (reconnecting) toast('已重新连接上次设备');
  // Older firmware may drop the long INFO response. It only feeds the log.
  session.info().then(info => {
    if (client === session) log(info.trim());
  }).catch(error => {
    if (client === session) log(`设备信息读取失败：${error.message}`, true);
  });
}
$('connectButton').addEventListener('click', async () => {
  if (!bluetooth) { toast('请使用支持 Web Bluetooth 的 Chrome / Edge'); return; }
  if (connectionPending || connectionMode) return;
  connectionPending = true;
  $('connectionHint').textContent = '正在搜索附近设备…';
  updateActionStates();
  let selected;
  try {
    log('等待选择 OPen_Data_Logger_main 设备…');
    selected = await bluetooth.requestDevice({ filters: [{ services: [SERVICE] }, { namePrefix: 'OPen_Data_Logger_main' }], optionalServices: [SERVICE] });
    await connectSelected(selected);
  } catch (error) {
    if (error.name === 'NotFoundError' && !selected) {
      $('connectionHint').textContent = '等待连接';
      log('已取消设备选择');
      return;
    }
    showConnectionError(error);
  } finally {
    connectionPending = false;
    updateActionStates();
  }
});
$('reconnectButton').addEventListener('click', async () => {
  if (!bluetooth?.getDevices) { toast('当前浏览器不支持记住设备，请重新搜索连接'); return; }
  if (connectionPending || connectionMode) return;
  connectionPending = true;
  $('connectionHint').textContent = '正在查找授权设备…';
  updateActionStates();
  try {
    const permitted = await bluetooth.getDevices();
    let lastName = '';
    let lastId = '';
    try {
      lastName = localStorage.getItem('ol-last-device') || '';
      lastId = localStorage.getItem('ol-last-device-id') || '';
    } catch {}
    const selected = permitted.find(item => lastId && item.id === lastId) ||
      permitted.find(item => item.name === lastName) || permitted.find(item => item.name?.startsWith('OPen_Data_Logger_main'));
    if (!selected) {
      $('connectionHint').textContent = '等待连接';
      toast('没有已授权的设备，请先点击连接设备');
      return;
    }
    await connectSelected(selected, true);
  } catch (error) { showConnectionError(error); }
  finally {
    connectionPending = false;
    updateActionStates();
  }
});
$('demoButton').addEventListener('click', () => {
  if (connectionPending) return;
  clearInterval(demoTimer);
  const tick = () => updateSample({ sequence: demoIndex, uptime: demoIndex * 1000,
    available: 1, temperature: 22 + Math.sin(demoIndex / 4) * 2,
    humidity: 58 + Math.cos(demoIndex / 5) * 5, pressure: 101325,
    vision: 0, sound: 0, batteryMv: 3900, batteryPercent: 68 });
  demoIndex = 0;
  connected('demo', 'Demo');
  bindFeatures(null, true);
  controlState = { ...emptyControl(), supportMask: 15, batteryMv: 3900, batteryPercent: 68,
    peripherals: PERIPHERAL.groveI2c | PERIPHERAL.device3v3 | PERIPHERAL.boost5v,
    groveVoltage: 1, groveRail: 1, chargeState: 2 };
  updateControlView();
  tick();
  demoTimer = setInterval(() => { demoIndex++; tick(); }, 1000);
  log('正在展示本地演示数据和控制面板，不代表真实硬件状态');
});
$('disconnectButton').addEventListener('click', () => {
  if (device) log('蓝牙已断开');
  disconnected();
});
$('configForm').addEventListener('submit', async event => {
  event.preventDefault();
  if (!client) { toast('请先连接蓝牙；演示模式不会写入设备'); return; }
  if (configPending) return;
  configPending = true;
  updateActionStates();
  try {
    const config = await client.setConfig(readConfigForm());
    fillConfig(config);
    saveProfile(config);
    configDirty = false;
    $('profileStatus').textContent = '配置已写入设备，并保存为本机预设。';
    toast('配置已写入设备 RAM'); log('设备配置更新成功');
  } catch (error) { toast(error.message); log(error.message, true); }
  finally { configPending = false; updateActionStates(); }
});
$('readButton').addEventListener('click', async () => {
  if (!client || configPending) { toast('请先连接设备或等待当前操作完成'); return; }
  if (configDirty && !window.confirm('读取会覆盖尚未写入的设置，是否继续？')) return;
  configPending = true;
  updateActionStates();
  try {
    fillConfig(await client.config());
    $('profileStatus').textContent = '当前显示设备返回的配置。';
    controlState = await client.control();
    updateControlView(); toast('已读取设备配置');
  } catch (error) { toast(error.message); }
  finally { configPending = false; updateActionStates(); }
});
$('configForm').addEventListener('input', () => {
  configDirty = true;
  $('profileStatus').textContent = client ? '设置已修改，点击“写入设备配置”后下发。' : '设置尚未保存到设备。';
  updateActionStates();
});
$('clearLog').addEventListener('click', () => { $('log').replaceChildren(); });
$('theme').addEventListener('click', () => {
  const dark = document.documentElement.dataset.theme === 'dark' ||
    (!document.documentElement.dataset.theme && matchMedia('(prefers-color-scheme: dark)').matches);
  document.documentElement.dataset.theme = dark ? 'light' : 'dark';
  try { localStorage.setItem('ol-theme', dark ? 'light' : 'dark'); } catch {}
  updateThemeLabel();
  document.querySelector('meta[name="theme-color"]').content = dark ? '#131c1a' : '#8FC31F';
});
try { const theme = localStorage.getItem('ol-theme'); if (theme) document.documentElement.dataset.theme = theme; } catch {}
updateThemeLabel();
$('browserHint').textContent = navigator.bluetooth ?
  '支持 Web Bluetooth。一次可连接一台手机或电脑。' :
  '当前浏览器不支持 Web Bluetooth。请使用 Android Chrome；iPhone Safari 不支持此连接方式。桌面 Chrome / Edge 也可使用。';
if (globalThis.openLoggerBluetooth) {
  $('browserHint').textContent = '一次只能连接一台手机或电脑。请先断开其他设备的蓝牙连接。';
} else if ('serviceWorker' in navigator && window.isSecureContext) {
  navigator.serviceWorker.register('./sw.js')
    .then(() => navigator.serviceWorker.ready)
    .then(() => {
      if (navigator.bluetooth && !matchMedia('(display-mode: standalone)').matches) {
        $('browserHint').textContent = '离线页面已就绪。安卓手机可在 Chrome 菜单中选择「添加到主屏幕」。';
      }
    })
    .catch(error => log(`离线页面准备失败，联网后请刷新重试（${error.message}）`, true));
}
updateControlView();
updateActionStates();


bindFeatures(null);
