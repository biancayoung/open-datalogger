/* Open Logger Link Protocol v1 — shared by firmware, Web App and desktop host. */
export const MAGIC = [0x4f, 0x4c];
export const VERSION = 1;
export const TYPES = Object.freeze({
  ping: 0x01, info: 0x02, getConfig: 0x03, setConfig: 0x04, sample: 0x05,
  files: 0x06, read: 0x07, getControl: 0x08, setControl: 0x09,
  runDiagnostic: 0x0a, diagnosticStatus: 0x0b, storage: 0x0c, telemetry: 0x0d,
  vision: 0x10, photo: 0x11, sync: 0x12, mirrorList: 0x13, mirrorRead: 0x14, syncTime: 0x15, syncTiming: 0x95, sdBench: 0x16, sdResult: 0x96, setTime: 0x17, timeState: 0x97,
  visionResponse: 0x90, photoResponse: 0x91, syncResponse: 0x92,
  pong: 0x81, infoResponse: 0x82, controlState: 0x88,
  configResponse: 0x83, sampleResponse: 0x85, filesResponse: 0x86,
  fileData: 0x87, diagnosticResult: 0x8a, diagnosticStatusResponse: 0x8b,
  storageResponse: 0x8c, telemetryResponse: 0x8d,
  ack: 0x8e, error: 0x8f,
});
export const MAX_FRAME = 1024;
export const MAX_FILE_CHUNK = 504;
const textEncoder = new TextEncoder();
const textDecoder = new TextDecoder();
export const SERVICE = '4f4c0001-0001-4f4c-0001-4f4c00000001';
export const RX_CHARACTERISTIC = '4f4c0002-0001-4f4c-0001-4f4c00000001';
export const TX_CHARACTERISTIC = '4f4c0003-0001-4f4c-0001-4f4c00000001';

export function crc16(data) {
  let crc = 0xffff;
  // Explicit finite-width arithmetic matches Zephyr crc16_ccitt's uint16_t seed.
  for (const byte of data) {
    const e = (crc ^ byte) & 0xff;
    const f = (e ^ ((e << 4) & 0xff)) & 0xff;
    crc = ((crc >>> 8) ^ ((f << 8) & 0xffff) ^ ((f << 3) & 0xffff) ^ (f >>> 4)) & 0xffff;
  }
  return crc;
}

export function encodeFrame(type, sequence = 0, payload = new Uint8Array()) {
  const data = payload instanceof Uint8Array ? payload : new Uint8Array(payload);
  if (data.length > MAX_FRAME - 9) throw new Error('Payload too large');
  const frame = new Uint8Array(8 + data.length + 2);
  const view = new DataView(frame.buffer);
  frame.set(MAGIC);
  frame[2] = VERSION;
  frame[3] = type;
  view.setUint16(4, data.length, true);
  view.setUint16(6, sequence & 0xffff, true);
  frame.set(data, 8);
  view.setUint16(frame.length - 2, crc16(frame.subarray(0, -2)), true);
  return frame;
}

export class FrameDecoder {
  constructor(onFrame, onLog = () => {}) {
    this.buffer = new Uint8Array(0);
    this.onFrame = onFrame;
    this.onLog = onLog;
  }
  push(input) {
    const incoming = input instanceof Uint8Array ? input : new Uint8Array(input);
    const data = new Uint8Array(this.buffer.length + incoming.length);
    data.set(this.buffer);
    data.set(incoming, this.buffer.length);
    this.buffer = data;
    let offset = 0;
    while (this.buffer.length - offset >= 2) {
      if (this.buffer[offset] !== MAGIC[0] || this.buffer[offset + 1] !== MAGIC[1]) {
        const end = this.buffer.indexOf(10, offset);
        const raw = this.buffer.slice(offset, end < 0 ? this.buffer.length : end + 1);
        const text = textDecoder.decode(raw).trim();
        if (text) this.onLog(text);
        offset += raw.length;
        continue;
      }
      if (this.buffer.length - offset < 8) break;
      if (this.buffer[offset + 2] !== VERSION) { offset++; continue; }
      const length = this.buffer[offset + 4] | (this.buffer[offset + 5] << 8);
      const total = length + 8 + 2;
      if (total > MAX_FRAME) { offset++; continue; }
      if (this.buffer.length - offset < total) break;
      const frame = this.buffer.slice(offset, offset + total);
      const view = new DataView(frame.buffer);
      if (crc16(frame.subarray(0, -2)) !== view.getUint16(total - 2, true)) { offset++; continue; }
      const payload = frame.slice(8, 8 + length);
      this.onFrame({ type: frame[3], sequence: view.getUint16(6, true), payload, raw: frame });
      offset += total;
    }
    this.buffer = this.buffer.slice(offset);
  }
  reset() { this.buffer = new Uint8Array(); }
}

export function encodeConfig({ name, sampleMs, liveMs, logging, demo }) {
  const encoded = textEncoder.encode(name);
  if (!encoded.length || encoded.length >= 24) throw new Error('设备名称需为 1–23 个 UTF-8 字节');
  if (!Number.isInteger(sampleMs) || sampleMs < 1000 || sampleMs > 86400000 ||
      !Number.isInteger(liveMs) || liveMs < 250 || liveMs > 60000) throw new Error('采样或预览间隔超出设备范围');
  const result = new Uint8Array(10 + encoded.length);
  const view = new DataView(result.buffer, result.byteOffset, result.byteLength);
  result[0] = encoded.length;
  view.setUint32(1, sampleMs, true);
  view.setUint32(5, liveMs, true);
  result[9] = (logging ? 1 : 0) | (demo ? 2 : 0);
  result.set(encoded, 10);
  return result;
}

export function decodeConfig(payload) {
  if (payload.length < 10 || payload[0] + 10 !== payload.length) throw new Error('配置响应格式不正确');
  const view = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
  return {
    name: textDecoder.decode(payload.subarray(10)),
    sampleMs: view.getUint32(1, true), liveMs: view.getUint32(5, true),
    logging: !!(payload[9] & 1), demo: !!(payload[9] & 2),
  };
}

export function decodeSample(payload) {
  if (payload.length !== 44) throw new Error('采样响应长度不正确');
  const view = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
  return {
    version: payload[1], sequence: view.getUint32(4, true),
    uptime: Number(view.getBigUint64(8, true)),
    available: view.getUint32(16, true), temperature: view.getInt32(20, true) / 100,
    humidity: view.getUint32(24, true) / 100, pressure: view.getInt32(28, true),
    vision: view.getUint32(32, true), sound: view.getUint32(36, true),
    batteryMv: view.getUint16(40, true), batteryPercent: payload[42] === 255 ? null : payload[42],
  };
}

export function controlRequest(item, value) {
  const payload = new Uint8Array(3);
  const view = new DataView(payload.buffer);
  payload[0] = item;
  view.setUint16(1, value, true);
  return payload;
}

export function decodeControl(payload) {
  if (payload.length !== 12) throw new Error('设备控制状态长度不正确');
  const view = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
  return {
    version: payload[0], powerMode: payload[1], groveVoltage: payload[2],
    batteryPercent: payload[3] === 255 ? null : payload[3],
    batteryMv: view.getUint16(4, true), chargeState: payload[6],
    chrgStaHigh: payload[9] !== 0, chargeDoneHigh: payload[10] !== 0,
    groveRail: payload[11] || payload[2],
    peripherals: payload[7], supportMask: payload[8],
  };
}

export const DIAGNOSTIC = Object.freeze({ imu: 1, mic: 2, lora: 4, sd: 8, all: 15 });
export const DIAGNOSTIC_STATUS = Object.freeze({ notRun: 0, running: 1, passed: 2, failed: 3, attention: 4 });

export function diagnosticRequest(mask) {
  if (!Number.isInteger(mask) || mask <= 0 || (mask & ~DIAGNOSTIC.all)) throw new Error('无效的硬件诊断选项');
  const payload = new Uint8Array(4);
  new DataView(payload.buffer).setUint32(0, mask, true);
  return payload;
}

export function decodeDiagnosticResult(payload) {
  if (payload.length < 12 || payload.length > 204 || payload[6] !== VERSION) throw new Error('诊断结果长度或版本不正确');
  const view = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
  const length = view.getUint32(8, true);
  if (length > 192 || payload.length !== 12 + length) throw new Error('诊断文本长度不正确');
  const text = new TextDecoder('utf-8', { fatal: true }).decode(payload.subarray(12));
  if (![DIAGNOSTIC_STATUS.passed, DIAGNOSTIC_STATUS.failed, DIAGNOSTIC_STATUS.attention].includes(payload[4])) {
    throw new Error('诊断结果状态无效');
  }
  return {
    mask: view.getUint32(0, true), status: payload[4], errno: payload[5], text,
  };
}

export function decodeDiagnosticStatus(payload) {
  if (payload.length !== 8 || payload[0] !== VERSION) throw new Error('诊断状态格式不正确');
  return {
    active: payload[1] === 1,
    requested: payload[2] | (payload[3] << 8),
    completed: payload[4] | (payload[5] << 8),
  };
}

export function decodeTelemetry(payload) {
  if (payload.length !== 52 || payload[0] !== 1) throw new Error('实时遥测数据长度或版本不正确');
  const view = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
  const axis = offset => [0, 1, 2].map(i => view.getInt32(offset + i * 4, true) / 1000);
  return {
    version: payload[0], flags: payload[1], imuError: payload[2], micError: payload[3],
    sequence: view.getUint32(4, true), imuAge: view.getUint32(8, true), micAge: view.getUint32(12, true),
    accel: axis(16), gyro: axis(28), micRms: view.getUint16(40, true), micPeak: view.getUint16(42, true),
    uptime: view.getUint32(44, true), soundEvents: view.getUint32(48, true),
    soundActive: !!(payload[1] & 16), imuValid: !!(payload[1] & 1), micValid: !!(payload[1] & 2),
    paused: !!(payload[1] & 4), sdMounted: !!(payload[1] & 8),
  };
}

export function decodeStorage(payload) {
  if (payload.length !== 13) throw new Error('存储状态长度不正确');
  const view = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
  return {
    mounted: payload[0] === 1, paused: payload[1] === 1, errno: payload[2],
    totalKiB: view.getUint32(3, true), freeKiB: view.getUint32(7, true),
  };
}

export const CONTROL_ITEM = Object.freeze({ powerMode: 1, groveVoltage: 2, peripherals: 3, device3v3: 4, boost5v: 5 });
export const POWER_MODE = Object.freeze({ active: 0, low: 1, ultraLow: 2 });
export const PERIPHERAL = Object.freeze({ sd: 1 << 0, groveI2c: 1 << 1, groveUart: 1 << 2, lora: 1 << 3, device3v3: 1 << 4, boost5v: 1 << 5 });
export const GROVE_LABEL = Object.freeze(['关闭转换', '3.3 V', '5 V']);
export const CONTROL_SUPPORT = Object.freeze({ powerMode: 1 << 0, groveVoltage: 1 << 1,
  peripherals: 1 << 2, ultraLow: 1 << 3, battery: 1 << 4, grove5v: 1 << 5, carrierRails: 1 << 6 });
export const CHARGE_LABEL = Object.freeze(['未知', '未充电', '充电中', '已充满', '充电异常', '电池未连接', '充电结束 / 可能未接电池']);

export function parseFileList(payload) {
  const files = [];
  let offset = 0;
  const decoder = textDecoder;
  if (payload.length === 1 && payload[0] === 0) return files;
  while (offset < payload.length) {
    const length = payload[offset++];
    if (length === 0 || offset + 4 + length > payload.length) throw new Error('文件列表格式不正确');
    const size = new DataView(payload.buffer, payload.byteOffset + offset, 4).getUint32(0, true);
    offset += 4;
    const name = decoder.decode(payload.subarray(offset, offset + length));
    offset += length;
    if (/[\/\\:]/.test(name) || name.startsWith('.')) throw new Error('不安全的文件名');
    files.push({ name, size });
  }
  return files;
}

export function fileReadRequest(name, offset = 0, length = MAX_FILE_CHUNK) {
  const encoded = textEncoder.encode(name);
  const payload = new Uint8Array(7 + encoded.length);
  const view = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
  view.setUint32(0, offset, true);
  view.setUint16(4, length, true);
  payload[6] = encoded.length;
  payload.set(encoded, 7);
  return payload;
}

export function formatBytes(bytes) {
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1048576) return `${(bytes / 1024).toFixed(1)} KB`;
  return `${(bytes / 1048576).toFixed(1)} MB`;
}

export function demoControlState(state, item, value) {
  const next = { ...state };
  switch (item) {
    case CONTROL_ITEM.powerMode:
      next.powerMode = value;
      break;
    case CONTROL_ITEM.groveVoltage:
      next.groveVoltage = value;
      next.groveRail = value;
      next.peripherals |= PERIPHERAL.groveI2c;
      break;
    case CONTROL_ITEM.peripherals:
      {
        const mask = (value >>> 8) || (PERIPHERAL.sd | PERIPHERAL.groveI2c | PERIPHERAL.groveUart | PERIPHERAL.lora);
        next.peripherals = (state.peripherals & ~mask) | (value & mask);
      }
      break;
    case CONTROL_ITEM.device3v3:
      if (value) {
        next.peripherals |= PERIPHERAL.device3v3;
        if (!next.groveRail) {
          next.groveVoltage = next.groveRail = 1;
          next.peripherals |= PERIPHERAL.groveI2c;
        }
      } else {
        next.peripherals &= ~(PERIPHERAL.device3v3 | PERIPHERAL.sd | PERIPHERAL.groveUart);
        if (next.groveRail === 1) {
          next.groveVoltage = next.groveRail = 0;
          next.peripherals &= ~PERIPHERAL.groveI2c;
        }
      }
      break;
    case CONTROL_ITEM.boost5v:
      if (value) {
        next.peripherals |= PERIPHERAL.boost5v;
        if (next.resumeDevice3v3) {
          next.resumeDevice3v3 = false;
          return demoControlState(next, CONTROL_ITEM.device3v3, 1);
        }
        break;
      }
      next.resumeDevice3v3 = !!(state.peripherals & PERIPHERAL.device3v3);
      next.peripherals = 0;
      next.groveVoltage = next.groveRail = 0;
      break;
  }
  return next;
}

// OLP extensions. State packets use fixed lengths and versioned layouts.
function blockView(bytes, length, version = 1) {
  if (bytes.length !== length || bytes[0] !== version) throw new Error('设备状态长度或版本错误');
  return new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
}

function fieldText(bytes, start, end) {
  const field = bytes.subarray(start, end);
  const zero = field.indexOf(0);
  return textDecoder.decode(zero < 0 ? field : field.subarray(0, zero));
}

export function decodeVision(bytes) {
  const view = blockView(bytes, 102);
  const flags = bytes[1];
  const length = view.getUint32(20, true);
  if (![0, 21].includes(bytes[7]) || length > 96 * 1024 || (flags & 32 && length < 4)) {
    throw new Error('无效的图像或手部数据');
  }
  const points = Array.from({ length: bytes[7] }, (_, i) => [bytes[60 + 2*i], bytes[61 + 2*i]]);
  return {
    supported: !!(flags & 1), powered: !!(flags & 2), enabled: !!(flags & 4),
    present: !!(flags & 8), busy: !!(flags & 16), ready: !!(flags & 32),
    saved: !!(flags & 64), hand: !!(flags & 128), error: bytes[2],
    fingers: view.getInt8(3), raw: view.getInt8(4), mask: bytes[5], score: bytes[6], points,
    frames: view.getUint32(8, true), age: view.getUint32(12, true),
    photoId: view.getUint32(16, true), length, crc: view.getUint32(24, true),
    captureError: bytes[28], saveError: bytes[29],
    id: fieldText(bytes,32,48), filename: fieldText(bytes,48,60),
  };
}

export function decodeSync(bytes) {
  const adaptive = !!(bytes[1] & 16);
  const delta = !!(bytes[1] & 32);
  const view = blockView(bytes, delta ? 152 : adaptive ? 120 : 96);
  if (delta && (!adaptive || bytes[144] > 4)) throw new Error('无效的分块同步状态');
  if (bytes[2] > 2 || bytes[3] > 9 ||
      (adaptive && (!(bytes[1] & 8) || bytes[96] > 4 || bytes[97] > 4))) throw new Error('无效的同步状态');
  return {
    supported: !!(bytes[1] & 1), active: !!(bytes[1] & 2), mounted: !!(bytes[1] & 4),
    lora24: !!(bytes[1] & 8), adaptive, delta, timed: !!(bytes[1] & 64), packing: !!(bytes[1] & 128),
    ...(delta ? {
      reused: view.getUint32(120, true), resumed: view.getUint32(124, true),
      blocks: view.getUint32(128, true), corrected: view.getUint32(132, true),
      pipeline: view.getUint32(136, true), checkpoint: view.getUint32(140, true), stage: bytes[144],
      sdTiming: !!(bytes[146] & 8), sdActive: !!(bytes[146] & 16),
      burstTiming: !!(bytes[146] & 4), windowSlots: bytes[147] & 127, txIrq: !!(bytes[147] & 128),
      benchmark: !!bytes[145], canStreamCrc: !!(bytes[146] & 1), streamCrc: (bytes[146] & 3) === 3,
      elapsedMs: view.getUint32(148, true),
    } : {}),
    ...(adaptive ? {
      rate: bytes[96], cap: bytes[97], signal: bytes[98] === 127 ? null : view.getInt8(98),
      seenRates: bytes[99], repairs: view.getUint32(100, true), changes: view.getUint16(104, true),
      loraRx: view.getUint16(106, true), flrcRx: view.getUint16(108, true),
      reason: bytes[110], down: bytes[111],
      transferMs: view.getUint32(112, true), transferBytes: view.getUint32(116, true),
    } : {}),
    role: bytes[2], phase: bytes[3], error: bytes[4], rssi: bytes[5] === 127 ? null : view.getInt8(5),
    threshold: view.getInt8(6), spread: bytes[7], total: view.getUint32(8, true),
    copied: view.getUint32(12, true), skipped: view.getUint32(16, true), bytes: view.getUint32(20, true),
    size: view.getUint32(24, true), offset: view.getUint32(28, true), remaining: view.getUint32(32, true),
    path: fieldText(bytes,36,92),
    txPackets: view.getUint16(92, true), rxPackets: view.getUint16(94, true),
  };
}

function decodeIO(view, start) {
  const get = offset => view.getUint32(start + offset, true);
  return { readMs:get(0), writeMs:get(4), syncMs:get(8), allocMs:get(12),
    syncs:get(16), reserved:get(20), fallback:get(24), readBytes:get(28), writtenBytes:get(32) };
}

export function decodeSdBench(bytes) {
  const view = blockView(bytes, 52);
  const phase = bytes[1], active = !!bytes[3], error = bytes[2];
  const size = view.getUint32(4,true), elapsedMs = view.getUint32(8,true), crc = view.getUint32(12,true);
  const io = decodeIO(view,16);
  if (phase > 6 || bytes[3] > 1 || active !== (phase >= 1 && phase <= 3) ||
      ![0,1048576,4194304,8388608].includes(size) || io.readBytes > size || io.writtenBytes > size ||
      (phase === 4 && (!size || error || io.readBytes !== size || io.writtenBytes !== size ||
       io.syncs !== size/262144 || io.reserved + io.fallback !== 1))) {
    throw new Error('SD 测速结果无效');
  }
  return {phase,active,error,size,elapsedMs,crc,...io};
}

export function decodeTiming(bytes) {
  const disk = bytes[0] === 4;
  const burst = disk || bytes[0] === 3;
  const packed = burst || bytes[0] === 2;
  const view = blockView(bytes, disk ? 132 : burst ? 92 : packed ? 52 : 44, disk ? 4 : burst ? 3 : packed ? 2 : 1);
  const get = i => view.getUint32(i, true);
  const total = get(4), ready = get(16), files = get(20), closing = get(28);
  const data = get(24), verify = get(36), confirmed = !!(bytes[3] & 1);
  if (bytes[1] > 2 || bytes[2] > 9 || [get(12), ready, files, closing, data, verify].some(t => t > total)
      || (confirmed && get(8) < total) || (closing && closing < files) || (files && files < ready)) {
    throw new Error('无效的链路计时');
  }
  if (packed && bytes[1] === 2 && bytes[2] === 6 && get(44) > get(32)) {
    throw new Error('无效的编码字节数');
  }
  if (burst && (get(56) > get(52) || get(60) > get(56) || get(76) > get(52) ||
      get(80) > get(84) || get(84) > total || get(88) > total)) {
    throw new Error('无效的滑动窗口统计');
  }
  const discoveryMs = ready || total;
  const manifestMs = ready ? (files || total) - ready : 0;
  const finishMs = closing ? total - closing : 0;
  return {
    role: bytes[1], phase: bytes[2], active: !!(bytes[3] & 2), elapsedMs: total,
    ...(packed ? { encodedBytes: get(44), packedBlocks: get(48), rawTest: !!(bytes[3] & 8) } : {}),
    ...(disk ? { io: { ...decodeIO(view,92), cursorMs:get(128) } } : {}),
    ...(burst ? { burst: { requests:get(52), wide:get(56), mixed:get(60), missing:get(64),
      head:get(68), tail:get(72), empty:get(76), firstMs:get(80), radioMs:get(84), sdWaitMs:get(88) } } : {}),
    confirmed, usedUncoded: !!(bytes[3] & 4), linkMs: confirmed ? get(8) : null, firstRxMs: get(12),
    discoveryMs, manifestMs, transferMs: data, verifyMs: verify, finishMs,
    otherMs: Math.max(0, total - discoveryMs - manifestMs - finishMs - data - verify),
    bytes: get(32), inventoryBytes: get(40),
  };
}

export function photoRequest(id, offset) {
  const bytes = new Uint8Array(8);
  const view = new DataView(bytes.buffer);
  view.setUint32(0, id, true);
  view.setUint32(4, offset, true);
  return bytes;
}

export function photoChunk(payload, id, offset, total) {
  if (payload.length <= 8 || payload.length > 512 || offset + payload.length - 8 > total) {
    throw new Error('照片分块长度错误');
  }
  const view = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
  if (view.getUint32(0, true) !== id || view.getUint32(4, true) !== offset) {
    throw new Error('照片编号或偏移错误');
  }
  return payload.subarray(8);
}

export function encodeSetTime(utcEpochS, tzOffsetMin = 0) {
  const epoch = typeof utcEpochS === 'bigint' ? utcEpochS : BigInt(Math.trunc(utcEpochS));
  if (epoch < 0n) throw new Error('UTC epoch must be non-negative');
  if (!Number.isInteger(tzOffsetMin) || tzOffsetMin < -720 || tzOffsetMin > 840) {
    throw new Error('Timezone offset minutes must be in [-720, 840]');
  }
  const bytes = new Uint8Array(10);
  const view = new DataView(bytes.buffer);
  view.setBigUint64(0, epoch, true);
  view.setInt16(8, tzOffsetMin, true);
  return bytes;
}

export function decodeTimeState(bytes) {
  const view = blockView(bytes, 20, 1);
  return {
    version: bytes[0],
    synced: !!(bytes[1] & 0x01),
    tzOffsetMin: view.getInt16(2, true),
    bootId: view.getUint32(4, true),
    utcEpochS: Number(view.getBigUint64(8, true)),
    uncertaintyMs: view.getUint32(16, true),
  };
}

export function crc32(bytes) {
  let crc = 0xffffffff;
  for (const byte of bytes) {
    crc ^= byte;
    for (let bit = 0; bit < 8; ++bit) crc = (crc >>> 1) ^ ((crc & 1) ? 0xedb88320 : 0);
  }
  return (crc ^ 0xffffffff) >>> 0;
}
