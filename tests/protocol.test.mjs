// SPDX-License-Identifier: Apache-2.0
import { OlpClient } from '../sdk/protocol/client.js';
import {
  crc16, encodeFrame, FrameDecoder, encodeConfig, decodeConfig, decodeSample, parseFileList, fileReadRequest,
  decodeControl, controlRequest, decodeStorage, decodeTelemetry, encodeSetTime, decodeTimeState, TYPES,
  CONTROL_SUPPORT, CHARGE_LABEL,
  DIAGNOSTIC, DIAGNOSTIC_STATUS, diagnosticRequest, decodeDiagnosticResult, decodeDiagnosticStatus,
} from '../sdk/protocol/olp.js';

let passed = 0;
function check(condition, message) {
  if (!condition) throw new Error(message);
  passed++;
}
function equal(actual, expected, message) {
  if (actual !== expected) throw new Error(`${message}: got ${actual}, expected ${expected}`);
  passed++;
}

const noStorage = decodeStorage(new Uint8Array(13));
equal(noStorage.mounted, false, 'Unmounted SD is a normal status, not an OLP error');
equal(noStorage.errno, 0, 'SD status is returned independently of last initialization error');
const storagePayload = new Uint8Array(13);
storagePayload.set([1, 0, 0, 0, 4, 0, 0, 0, 2, 0, 0]);
equal(decodeStorage(storagePayload).totalKiB, 1024, 'Mounted SD capacity');
equal(decodeStorage(storagePayload).freeKiB, 512, 'Mounted SD free space');

const telemetryPayload = new Uint8Array(52);
const telemetryView = new DataView(telemetryPayload.buffer);
telemetryPayload.set([1, 0x1b, 0, 0]);
telemetryView.setUint32(4, 1234, true);
telemetryView.setUint32(8, 20, true);
telemetryView.setUint32(12, 30, true);
telemetryView.setInt32(16, 212, true);
telemetryView.setInt32(20, -209, true);
telemetryView.setInt32(24, 10335, true);
telemetryView.setInt32(28, -1539, true);
telemetryView.setUint16(40, 14, true);
telemetryView.setUint16(42, 45, true);
telemetryView.setUint32(48, 42, true);
const telemetry = decodeTelemetry(telemetryPayload);
equal(telemetry.imuValid && telemetry.micValid && telemetry.sdMounted, true, 'Independent live sensor and SD status bits');
equal(telemetry.accel.join(','), '0.212,-0.209,10.335', 'Signed accelerometer telemetry in g');
equal(telemetry.gyro[0], -1.539, 'Signed gyroscope telemetry in degrees/s');
equal(telemetry.micPeak, 45, 'Raw microphone peak');
equal(telemetry.soundEvents, 42, 'Acoustic event count in reserved telemetry bytes');
equal(telemetry.soundActive, true, 'Acoustic event active flag');
let invalidTelemetryRejected = false;
try { decodeTelemetry(new Uint8Array(51)); } catch { invalidTelemetryRejected = true; }
check(invalidTelemetryRejected, 'Truncated telemetry is rejected');

// Zephyr crc16_ccitt() implements reflected input/output, polynomial 0x1021 (KERMIT/X25 family).
equal(crc16(new TextEncoder().encode('123456789')), 0x6f91, 'CRC16/KERMIT check vector');
const original = { name: 'Forest 01', sampleMs: 10000, liveMs: 1000, logging: true, demo: false };
const config = decodeConfig(encodeConfig(original));
equal(JSON.stringify(config), JSON.stringify(original), 'Config binary round trip');

const samplePayload = new Uint8Array(44);
const view = new DataView(samplePayload.buffer);
samplePayload[1] = 1;
view.setUint32(4, 42, true);
view.setBigUint64(8, 123456n, true);
view.setUint32(16, 1, true);
view.setInt32(20, -550, true);
view.setUint32(24, 6789, true);
view.setInt32(28, 101325, true);
view.setUint16(40, 3750, true);
samplePayload[42] = 63;
const sample = decodeSample(samplePayload);
equal(sample.temperature, -5.5, 'Signed temperature');
equal(sample.humidity, 67.89, 'Humidity');
equal(sample.uptime, 123456, '64-bit uptime');
equal(sample.batteryPercent, 63, 'Sample battery percentage');
samplePayload[42] = 255;
equal(decodeSample(samplePayload).batteryPercent, null, 'Unknown sample battery percentage');

const frame = encodeFrame(0x85, 0x1234, samplePayload);
let decoded;
const decoder = new FrameDecoder(value => { decoded = value; });
for (const byte of frame) decoder.push(new Uint8Array([byte]));
equal(frame[6], 0x34, 'Frame sequence low byte');
equal(frame[7], 0x12, 'Frame sequence high byte');
equal(frame.length, 54, 'Frame overhead is exactly 10 bytes');
equal(decoded.sequence, 0x1234, 'Byte-at-a-time frame sequence');
equal(decoded.payload.length, 44, 'Byte-at-a-time payload');
const corrupt = frame.slice(); corrupt[12] ^= 0x80;
let count = 0;
const guarded = new FrameDecoder(() => count++);
guarded.push(corrupt);
equal(count, 0, 'Corrupted frame rejected');
guarded.push(frame);
equal(count, 1, 'Decoder resynchronizes after corruption');

const listPayload = new Uint8Array([7, 32, 0, 0, 0, ...new TextEncoder().encode('ENV.CSV')]);
equal(parseFileList(listPayload)[0].name, 'ENV.CSV', 'File list parsing');
equal(parseFileList(listPayload)[0].size, 32, 'File size parsing');
equal(fileReadRequest('ENV.CSV', 32, 504).length, 14, 'File read request size');

const control = new Uint8Array(12);
control[1] = 2;
control[2] = 1;
control[3] = 68;
control[4] = 0x4e;
control[5] = 0x0f;
control[6] = 2;
control[7] = 3;
control[8] = 31;
control[9] = 0;
control[10] = 1;
const controlState = decodeControl(control);
equal(controlState.powerMode, 2, 'Ultra-low power state');
equal(controlState.groveVoltage, 1, 'Grove voltage state');
equal(controlState.groveRail, 1, 'Legacy control response uses the enabled voltage');
equal(controlState.batteryMv, 3918, 'Battery millivolts');
equal(controlState.batteryPercent, 68, 'Battery percentage');
equal(controlState.chrgStaHigh, false, 'CHRG_STA low is preserved in control state');
equal(controlState.chargeDoneHigh, true, 'CHRG_DONE high is preserved in control state');
equal(CHARGE_LABEL[5], '电池未连接', 'Battery disconnected charge label');
equal(CHARGE_LABEL[6], '充电结束 / 可能未接电池', 'Ambiguous CN3165 termination label');
equal(controlState.peripherals, 3, 'Peripheral mask');
equal(controlState.supportMask & CONTROL_SUPPORT.ultraLow, CONTROL_SUPPORT.ultraLow, 'Ultra-low support bit');
control[2] = 0;
control[8] |= CONTROL_SUPPORT.grove5v;
control[11] = 2;
equal(decodeControl(control).groveRail, 2, 'Grove can retain 5 V with the converter off');
control[2] = 1;
control[8] = 31;
control[11] = 0;

const controlRequestFrame = controlRequest(1, 0x1234);
equal(controlRequestFrame[0], 1, 'Control item');
equal(controlRequestFrame[2], 0x12, 'Control value high byte');
const controlClient = new OlpClient({
  write: async f => {
    const sequence = new DataView(f.buffer).getUint16(6, true);
    equal(f[3], 0x09, 'SET_CONTROL request type');
    equal(f[8], 3, 'Peripheral control item');
    equal(f[9], 0x0f, 'Peripheral control mask');
    controlClient.decoder.push(encodeFrame(0x88, sequence, control));
  },
});
const setControlState = await controlClient.setControl(3, 0x0f);
equal(setControlState.peripherals, 3, 'SET_CONTROL response returns the device state');
equal(setControlState.supportMask & CONTROL_SUPPORT.peripherals, CONTROL_SUPPORT.peripherals, 'Peripheral control support bit');

equal(diagnosticRequest(DIAGNOSTIC.all)[0], 15, 'Diagnostic all mask');
equal(diagnosticRequest(DIAGNOSTIC.imu | DIAGNOSTIC.sd)[0], 9, 'Combined diagnostic mask');
const diagnosticText = new TextEncoder().encode('WHO_AM_I=0x6a; OK');
const diagnosticPayload = new Uint8Array(12 + diagnosticText.length);
new DataView(diagnosticPayload.buffer).setUint32(0, DIAGNOSTIC.imu, true);
diagnosticPayload[4] = DIAGNOSTIC_STATUS.passed;
diagnosticPayload[6] = 1;
new DataView(diagnosticPayload.buffer).setUint32(8, diagnosticText.length, true);
diagnosticPayload.set(new TextEncoder().encode('WHO_AM_I=0x6a; OK'), 12);
equal(decodeDiagnosticResult(diagnosticPayload).mask, DIAGNOSTIC.imu, 'Diagnostic result identity');
equal(decodeDiagnosticResult(diagnosticPayload).text, 'WHO_AM_I=0x6a; OK', 'Diagnostic UTF-8 text');
const diagnosticStatus = new Uint8Array([1, 1, 15, 0, 5, 0, 0, 0]);
equal(decodeDiagnosticStatus(diagnosticStatus).requested, 15, 'Diagnostic status mask');
equal(decodeDiagnosticStatus(diagnosticStatus).completed, 5, 'Diagnostic completed mask');
const diagnosticClient = new OlpClient({
  write: async f => {
    const sequence = new DataView(f.buffer).getUint16(6, true);
    equal(f[3], 0x0a, 'Diagnostic request type');
    diagnosticClient.decoder.push(encodeFrame(0x8b, sequence, diagnosticStatus));
  },
});
equal((await diagnosticClient.runDiagnostic(DIAGNOSTIC.all)).active, true, 'Diagnostic client start');

let rejected = false;
try { diagnosticRequest(0); } catch { rejected = true; }
check(rejected, 'Empty diagnostic request rejected');
rejected = false;
try { decodeDiagnosticResult(diagnosticPayload.slice(0, -1)); } catch { rejected = true; }
check(rejected, 'Truncated diagnostic result rejected');
rejected = false;
try { const invalid = diagnosticPayload.slice(); invalid[6] = 2; decodeDiagnosticResult(invalid); } catch { rejected = true; }
check(rejected, 'Wrong diagnostic format version rejected');
rejected = false;
try { const invalid = diagnosticPayload.slice(); invalid[4] = 1; decodeDiagnosticResult(invalid); } catch { rejected = true; }
check(rejected, 'Running state cannot be reported as a completed result');
rejected = false;
try { const invalid = diagnosticPayload.slice(); invalid.set([0xf0, 0x80, 0x80], 12); decodeDiagnosticResult(invalid); } catch { rejected = true; }
check(rejected, 'Invalid UTF-8 diagnostic text rejected');

const splitStatusClient = new OlpClient({
  write: async f => {
    const sequence = new DataView(f.buffer).getUint16(6, true);
    const response = encodeFrame(0x8b, sequence, diagnosticStatus);
    splitStatusClient.decoder.push(response.subarray(0, 11));
    splitStatusClient.decoder.push(response.subarray(11));
  },
});
equal((await splitStatusClient.diagnosticStatus()).completed, 5, 'Fragmented diagnostic status response');

const client = new OlpClient({ write: async () => {} });
const eventFrames = [];
client.onEvent = event => eventFrames.push(event);
client.decoder.push(encodeFrame(0x85, 7, samplePayload));
equal(eventFrames.length, 1, 'Unsolicited samples do not enter pending map');

const data = new Uint8Array(700).map((_, index) => index & 0xff);
client.write = async f => {
  const v = new DataView(f.buffer);
  equal(v.getUint16(6, true), client.sequence, 'Request sequence matches encoder');
  const fileOffset = v.getUint32(8, true);
  const size = Math.min(v.getUint16(12, true), data.length - fileOffset);
  const payload = new Uint8Array(8 + size);
  payload.set(data.subarray(fileOffset, fileOffset + size), 8);
  const responseView = new DataView(payload.buffer);
  responseView.setUint32(0, fileOffset + size, true);
  responseView.setUint32(4, data.length, true);
  const response = encodeFrame(0x87, client.sequence, payload);
  client.decoder.push(response.subarray(0, 17));
  client.decoder.push(response.subarray(17));
};
const blob = await client.download('ENV.CSV', data.length - 250);
const downloaded = new Uint8Array(await blob.arrayBuffer());
equal(blob.size, data.length, 'Download handles multiple frames');
check(downloaded.every((value, index) => value === data[index]), 'Chunked download bytes match');

const timeoutClient = new OlpClient({ write: async () => {}, timeout: 20 });
let timeoutError;
try { await timeoutClient.info(); } catch (error) { timeoutError = error; }
equal(timeoutError.code, 'OLP_TIMEOUT', 'Timeout error category');
equal(timeoutError.requestType, 0x02, 'Timeout retains request type');
check(/GET_INFO/.test(timeoutError.message) && /seq 1/.test(timeoutError.message), 'Timeout names request and sequence');
let lateResponse;
timeoutClient.onEvent = f => { lateResponse = f; };
timeoutClient.decoder.push(encodeFrame(0x82, 1, new TextEncoder().encode('late')));
equal(lateResponse?.sequence, 1, 'Late response is delivered as an event, not matched to a new request');
let nextTimeoutSequence;
timeoutClient.write = async f => {
  nextTimeoutSequence = new DataView(f.buffer).getUint16(6, true);
  timeoutClient.decoder.push(encodeFrame(0x82, nextTimeoutSequence, new TextEncoder().encode('fresh')));
};
equal(await timeoutClient.info(), 'fresh', 'Request after a timeout still resolves');
equal(nextTimeoutSequence, 2, 'Late response does not consume the next request sequence');

const interrupted = new OlpClient({
  write: async () => {
    interrupted.cancel();
    await new Promise(resolve => setTimeout(resolve, 10));
    throw new Error('Late GATT write failure');
  },
});
let disconnectError;
try { await interrupted.config(); } catch (error) { disconnectError = error; }
equal(disconnectError?.message, '连接已断开', 'Disconnect during write rejects the request immediately');
equal(interrupted.pending.size, 0, 'Disconnect clears the pending request');

const errorClient = new OlpClient({
  write: async f => {
    const sequence = new DataView(f.buffer).getUint16(6, true);
    errorClient.decoder.push(encodeFrame(0x8f, sequence, new Uint8Array([6, 16])));
  },
});
let deviceError;
try { await errorClient.storage(); } catch (error) { deviceError = error; }
equal(deviceError.code, 'OLP_DEVICE_ERROR', 'Device error category');
check(/GET_STORAGE/.test(deviceError.message) && /errno 16/.test(deviceError.message), 'Device error names request and errno');

const wrapClient = new OlpClient({
  write: async f => {
    const sequence = new DataView(f.buffer).getUint16(6, true);
    equal(sequence, 1, 'Wrapped sequence skips an active pending ID');
    wrapClient.decoder.push(encodeFrame(0x82, sequence, new TextEncoder().encode('wrapped')));
  },
});
wrapClient.sequence = 0xffff;
const heldTimer = setTimeout(() => {}, 1000);
wrapClient.pending.set(0, { timer: heldTimer, response: 0x82, type: 0x02, name: 'held' });
equal(await wrapClient.info(), 'wrapped', 'Sequence wrap skips active pending request');
clearTimeout(heldTimer);
wrapClient.pending.delete(0);

const timeReq = encodeSetTime(1767080000, 480);
equal(timeReq.length, 10, 'OLP_SET_TIME request payload is 10 bytes');
const timeResp = new Uint8Array(20);
const timeView = new DataView(timeResp.buffer);
timeResp[0] = 1;
timeResp[1] = 1;
timeView.setInt16(2, 480, true);
timeView.setUint32(4, 15, true);
timeView.setBigUint64(8, 1767080000n, true);
timeView.setUint32(16, 250, true);
const decodedTime = decodeTimeState(timeResp);
equal(decodedTime.synced, true, 'OLP_TIME_STATE synced flag');
equal(decodedTime.tzOffsetMin, 480, 'OLP_TIME_STATE timezone offset');
equal(decodedTime.bootId, 15, 'OLP_TIME_STATE boot_id');
equal(decodedTime.utcEpochS, 1767080000, 'OLP_TIME_STATE utc_epoch_s');
equal(decodedTime.uncertaintyMs, 250, 'OLP_TIME_STATE uncertainty_ms');

const timeClient = new OlpClient({
  write: async f => {
    const type = f[3];
    const sequence = new DataView(f.buffer).getUint16(6, true);
    equal(type, TYPES.setTime, 'OlpClient.setTime sends OLP_SET_TIME (0x17)');
    timeClient.decoder.push(encodeFrame(TYPES.timeState, sequence, timeResp));
  },
});
const setTimeResult = await timeClient.setTime(1767080000, 480);
equal(setTimeResult.bootId, 15, 'OlpClient.setTime decodes bootId');
equal(setTimeResult.synced, true, 'OlpClient.setTime decodes synced');

console.log(`Protocol tests passed: ${passed} assertions`);
