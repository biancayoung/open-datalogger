import { decodeSdBench, decodeVision, decodeSync, decodeTiming, encodeSetTime, decodeTimeState, photoRequest, photoChunk, crc32, FrameDecoder, MAX_FILE_CHUNK, encodeFrame, encodeConfig, decodeConfig, decodeSample, parseFileList, fileReadRequest, decodeControl, controlRequest, diagnosticRequest, decodeDiagnosticStatus, decodeStorage, decodeTelemetry, TYPES } from './olp.js';

const REQUEST_NAMES = Object.freeze({
  0x01: 'PING', 0x02: 'GET_INFO', 0x03: 'GET_CONFIG', 0x04: 'SET_CONFIG',
  0x05: 'GET_SAMPLE', 0x06: 'LIST_FILES', 0x07: 'READ_FILE', 0x08: 'GET_CONTROL',
  0x09: 'SET_CONTROL', 0x0a: 'RUN_DIAG', 0x0b: 'GET_DIAG', 0x0c: 'GET_STORAGE',
  0x0d: 'GET_TELEMETRY', 0x10: 'VISION', 0x11: 'PHOTO', 0x12: 'SYNC', 0x13: 'MIRROR_LIST', 0x14: 'MIRROR_READ', 0x15: 'SYNC_TIME', 0x16: 'SD_BENCH', 0x17: 'SET_TIME',
});
function requestName(type) {
  return REQUEST_NAMES[type] || `OLP_0x${type.toString(16).padStart(2, '0')}`;
}
function requestError(message, details) {
  return Object.assign(new Error(message), details);
}

export class OlpClient {
  constructor({ write, onFrame, onLog = () => {}, timeout = 2500 }) {
    this.write = write;
    this.timeout = timeout;
    this.sequence = 0;
    this.pending = new Map();
    this.onEvent = () => {};
    this.decoder = new FrameDecoder(frame => this.receive(frame), onLog);
  }

  receive(frame) {
    if ((frame.type === TYPES.telemetryResponse && !frame.sequence) || (frame.type === TYPES.sampleResponse && !this.pending.has(frame.sequence))) {
      this.onEvent(frame);
      return;
    }
    const pending = this.pending.get(frame.sequence);
    if (pending && (frame.type === 0x8f || frame.type === pending.response)) {
      clearTimeout(pending.timer);
      this.pending.delete(frame.sequence);
      if (frame.type === 0x8f) {
        pending.reject(requestError(
          `${pending.name} 设备错误 ${frame.payload[0]} (errno ${frame.payload[1]}, seq ${frame.sequence})`,
          { code: 'OLP_DEVICE_ERROR', requestType: pending.type, sequence: frame.sequence, deviceError: frame.payload[0], errno: frame.payload[1] },
        ));
      } else {
        pending.resolve(frame.payload);
      }
    } else {
      this.onEvent(frame);
    }
  }

  async request(type, payload, response = type | 0x80, timeout = this.timeout) {
    const name = requestName(type);
    let sequence;
    do { sequence = ++this.sequence & 0xffff; } while (this.pending.has(sequence));
    const frame = encodeFrame(type, sequence, payload);
    const promise = new Promise((resolve, reject) => {
      this.pending.set(sequence, { resolve, reject, response, type, name, timer: setTimeout(() => {
        this.pending.delete(sequence);
        reject(requestError(
          `${name} 响应超时（seq ${sequence}，${timeout} ms）`,
          { code: 'OLP_TIMEOUT', requestType: type, sequence, timeout },
        ));
      }, timeout) });
    });
    try {
      // A disconnect can cancel the response while the GATT write is still pending.
      const [, payloadBytes] = await Promise.all([this.write(frame), promise]);
      return payloadBytes;
    } catch (error) {
      clearTimeout(this.pending.get(sequence)?.timer);
      this.pending.delete(sequence);
      throw error;
    }
  }

  async info() { return new TextDecoder().decode(await this.request(0x02)); }
  async config() { return decodeConfig(await this.request(0x03)); }
  async setConfig(config) { return decodeConfig(await this.request(0x04, encodeConfig(config), 0x83)); }
  async sample() { return decodeSample(await this.request(0x05)); }
  async telemetry() { return decodeTelemetry(await this.request(TYPES.telemetry, undefined, TYPES.telemetryResponse)); }
  async files(mirror = false) { return parseFileList(await this.request(mirror ? TYPES.mirrorList : TYPES.files)); }
  async control() { return decodeControl(await this.request(0x08, undefined, 0x88)); }
  async storage() { return decodeStorage(await this.request(TYPES.storage, undefined, TYPES.storageResponse)); }
  async timeState() { return decodeTimeState(await this.request(TYPES.setTime, undefined, TYPES.timeState)); }
  async setTime(utcEpochS = Math.floor(Date.now() / 1000), tzOffsetMin = -new Date().getTimezoneOffset()) {
    return decodeTimeState(await this.request(TYPES.setTime, encodeSetTime(utcEpochS, tzOffsetMin), TYPES.timeState));
  }
  async setControl(item, value) {
    const timeout = item === 3 ? 6000 : item === 2 ? 4000 : this.timeout;
    return decodeControl(await this.request(0x09, controlRequest(item, value), 0x88, timeout));
  }
  async runDiagnostic(mask) {
    return decodeDiagnosticStatus(await this.request(TYPES.runDiagnostic, diagnosticRequest(mask), TYPES.diagnosticStatusResponse));
  }
  async diagnosticStatus() { return decodeDiagnosticStatus(await this.request(TYPES.diagnosticStatus, undefined, TYPES.diagnosticStatusResponse)); }

  async download(name, _listedSize, onProgress = () => {}, mirror = false) {
    const parts = [];
    let offset = 0;
    let totalSize = null;
    for (;;) {
      const wanted = totalSize === null ? MAX_FILE_CHUNK : Math.min(MAX_FILE_CHUNK, totalSize - offset);
      const payload = await this.request(mirror ? TYPES.mirrorRead : TYPES.read, fileReadRequest(name, offset, wanted), mirror ? 0x94 : 0x87, 6000);
      if (payload.length < 8) throw new Error('文件响应不完整');
      const view = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
      const next = view.getUint32(0, true);
      const total = view.getUint32(4, true);
      if (totalSize !== null && total !== totalSize) throw new Error('文件在读取中发生变化，请重试');
      totalSize = total;
      const chunk = payload.subarray(8);
      if (chunk.length > wanted || next !== offset + chunk.length || next > total) throw new Error('文件偏移校验失败，请重试');
      if (!chunk.length && total > 0) throw new Error('文件响应为空，请重试');
      if (chunk.length) parts.push(chunk.slice());
      offset = next;
      onProgress(offset, totalSize);
      if (offset >= totalSize) break;
    }
    return new Blob(parts, { type: /\.jpe?g$/i.test(name) ? 'image/jpeg' : 'text/csv;charset=utf-8' });
  }

  async vision(action) {
    if (action !== undefined && ![0, 1, 2, 3].includes(action)) throw new Error('相机操作无效');
    return decodeVision(await this.request(TYPES.vision, action === undefined ? undefined : [action]));
  }

  async sync(role, threshold = -105, cap = 0, benchmark = false, rawTest = false, streamCrc = false) {
    if (typeof streamCrc !== 'boolean' || (streamCrc && role !== 2)) throw new Error('仅 B 端可选择整文件快速校验');
    if (rawTest && !benchmark) throw new Error('仅测速允许使用原样传输');
    if (benchmark && role !== 2) throw new Error('只能由 B 发起全量测速');
    if (role !== undefined && (![0, 1, 2].includes(role) || !Number.isInteger(threshold) || threshold < -120 || threshold > -10 ||
        !Number.isInteger(cap) || cap < 0 || cap > 4 || (role !== 2 && cap))) {
      throw new Error('同步角色或信号门限无效');
    }
    // OLP 0x12 was also used by the BLE-only firmware. Probe the transport
    // before each action, even when a different device was just connected.
    const state = decodeSync(await this.request(TYPES.sync));
    if (role === undefined) return state;
    if (!state.lora24) throw new Error('当前固件未支持 2.4 GHz LoRa 同步，请先升级固件');
    if (!state.supported) throw new Error('LR2021 无法使用，请检查模块');
    if (role && !state.delta) throw new Error('请将两台主板升级到 0.7.0 或更高版本');
    if (role && state.sdActive) throw new Error('正在进行 SD 卡独立测速');
    if (role && state.active) throw new Error('同步已启动，请先停止当前传输');
    if (role && !state.mounted) throw new Error('请先挂载 SD 卡');
    if (!role && !state.active) return state;
    const data = role === 0 ? [0] : [role, threshold, 0x26, cap];
    if (rawTest && !state.packing) throw new Error('设备不支持原样测速');
    if (streamCrc && !state.canStreamCrc) throw new Error('请升级接收端固件后再选择快速校验');
    if (streamCrc) data.push(rawTest ? 2 : benchmark ? 1 : 0, 1);
    else if (benchmark) data.push(rawTest ? 2 : 1);
    const updated = decodeSync(await this.request(TYPES.sync, data));
    if (role === 2 && updated.streamCrc !== streamCrc) throw new Error('设备返回的校验方式与请求不符');
    if (!updated.lora24 || (role && !updated.delta)) throw new Error('同步响应与协议不符，请重新连接');
    return updated;
  }

  async syncTiming(extended = false, burst = false, disk = false) {
    return decodeTiming(await this.request(TYPES.syncTime, disk ? [4] : burst ? [3] : extended ? [2] : undefined, TYPES.syncTiming));
  }

  async sdBench(mib) {
    if (mib !== undefined) {
      if (![0,1,4,8].includes(mib)) throw new Error('请选择 1、4 或 8 MiB');
      const s = await this.sync();
      if (!s.sdTiming) throw new Error('请先升级到 0.12.0 或更新的主固件');
      if (mib && (!s.mounted || s.active || s.sdActive)) throw new Error('SD 卡不可用或有任务进行中');
    }
    const data = mib === undefined ? undefined : mib ? [1,0x53,mib] : [0];
    return decodeSdBench(await this.request(TYPES.sdBench,data,TYPES.sdResult));
  }

  async setSyncCap(cap) {
    if (!Number.isInteger(cap) || cap < 0 || cap > 4) throw new Error('无效的 FLRC 速率上限');
    const state = await this.sync();
    if (!state.delta || !state.active || state.role !== 2 || state.phase === 9) {
      throw new Error('仅接收端同步时可调整速率上限');
    }
    const updated = decodeSync(await this.request(TYPES.sync, [3, cap, 0x26]));
    if (!updated.delta || updated.cap !== cap) throw new Error('设备未确认速率上限');
    return updated;
  }

  async capturePhoto(save, onProgress = () => {}, valid = () => true) {
    const check = () => { if (!valid()) throw new Error('会话已断开'); };
    check();
    let state = await this.vision(save ? 3 : 2);
    const id = state.photoId;
    const deadline = Date.now() + 30000;
    while (state.busy) {
      if (Date.now() > deadline) throw new Error('拍照超时，请检查摄像头');
      await new Promise(resolve => setTimeout(resolve, 150));
      check();
      state = await this.vision();
      if (state.photoId !== id) throw new Error('照片已被替换，请重新拍摄');
    }
    if (state.captureError || !state.ready || !id || !state.length) {
      throw new Error('拍照失败，错误码 ' + state.captureError);
    }
    const data = new Uint8Array(state.length);
    let offset = 0;
    while (offset < data.length) {
      check();
      const payload = await this.request(TYPES.photo, photoRequest(id, offset), TYPES.photoResponse, 6000);
      const chunk = photoChunk(payload, id, offset, data.length);
      data.set(chunk, offset);
      offset += chunk.length;
      onProgress(offset, data.length);
    }
    check();
    if (crc32(data) !== state.crc || data[0] !== 255 || data[1] !== 216 ||
        data[data.length - 2] !== 255 || data[data.length - 1] !== 217) {
      throw new Error('照片校验失败，请重拍');
    }
    return { state, blob: new Blob([data], { type: 'image/jpeg' }) };
  }

  cancel() {
    for (const [sequence, pending] of this.pending) {
      clearTimeout(pending.timer);
      pending.reject(new Error('连接已断开'));
      this.pending.delete(sequence);
    }
    this.decoder.reset();
  }
}

