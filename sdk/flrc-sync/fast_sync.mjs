#!/usr/bin/env node
// SPDX-License-Identifier: Apache-2.0
// Fast 2-board LR2021/FLRC incremental mirror + artifact byte/CRC verification.
// Zero hardcoded serial ports or machine paths; verifies every newly copied artifact (or requested files).
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { setTimeout as sleep } from 'node:timers/promises';
import { fileURLToPath, pathToFileURL } from 'node:url';
import path from 'node:path';
import fs from 'node:fs';

function parseArgs(argv) {
  const positional = [];
  const opts = { protocolDir: '', stationSerial: '', collectorSerial: '', verifyFiles: [], rateCap: 1 };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === '--protocol-dir') opts.protocolDir = argv[++i] || '';
    else if (a === '--station-serial') opts.stationSerial = argv[++i] || '';
    else if (a === '--collector-serial') opts.collectorSerial = argv[++i] || '';
    else if (a === '--rate-cap') {
      const raw = argv[++i];
      const parsed = Number.parseInt(raw, 10);
      assert(Number.isInteger(parsed) && parsed >= 0 && parsed <= 4, `--rate-cap must be an integer in 0..4 (got ${raw})`);
      opts.rateCap = parsed;
    } else if (a === '--verify-files') {
      const list = (argv[++i] || '').split(',').map(s => s.trim()).filter(Boolean);
      opts.verifyFiles.push(...list);
    } else if (!a.startsWith('--')) {
      positional.push(a);
    }
  }
  return { stationPort: positional[0], collectorPort: positional[1], ...opts };
}

const args = parseArgs(process.argv.slice(2));
assert(
  args.stationPort && args.collectorPort,
  'Usage: node fast_sync.mjs <stationPort> <collectorPort> [--rate-cap 0..4] [--protocol-dir DIR] [--station-serial ID] [--collector-serial ID] [--verify-files f1,f2]'
);

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const candidates = [
  args.protocolDir,
  process.env.OPENLOGGER_PROTOCOL_DIR,
  path.resolve(scriptDir, '../protocol'),
].filter(Boolean);
const protocolDir = candidates.find(dir => fs.existsSync(path.join(dir, 'client.js')));
assert(protocolDir, 'Could not locate sdk/protocol/client.js (pass --protocol-dir or set OPENLOGGER_PROTOCOL_DIR)');

const { OlpClient } = await import(pathToFileURL(path.join(protocolDir, 'client.js')).href);
const { crc32 } = await import(pathToFileURL(path.join(protocolDir, 'olp.js')).href);

const stationSerial = args.stationSerial || process.env.OPENLOGGER_STATION_SERIAL || '';
const collectorSerial = args.collectorSerial || process.env.OPENLOGGER_COLLECTOR_SERIAL || '';

const bridge = String.raw`
import sys, threading, serial
from serial.tools.list_ports import comports
port = sys.argv[1]
expected_serial = sys.argv[2] if len(sys.argv) > 2 else ""
if expected_serial:
    if not any(d.device == port and d.vid == 0x2886 and d.serial_number == expected_serial for d in comports()):
        raise SystemExit(f"Unexpected board on {port} (expected serial {expected_serial})")
else:
    if not any(d.device == port and d.vid == 0x2886 for d in comports()):
        raise SystemExit(f"No Seeed/XIAO USB board (VID 0x2886) found on {port}")
with serial.Serial(port, 115200, timeout=.03, write_timeout=2) as s:
    def send():
        while True:
            data = sys.stdin.buffer.read1(2048)
            if not data:
                break
            s.write(data)
    tx = threading.Thread(target=send, daemon=True)
    tx.start()
    while tx.is_alive():
        data = s.read(max(1, s.in_waiting))
        if data:
            sys.stdout.buffer.write(data)
            sys.stdout.buffer.flush()
`;

function connectBoard(portName, probeSerial) {
  const proc = spawn('python', ['-B', '-c', bridge, portName, probeSerial], {
    stdio: ['pipe', 'pipe', 'inherit'],
    windowsHide: true,
  });
  const client = new OlpClient({ timeout: 6000, write: bytes => proc.stdin.write(bytes) });
  proc.stdout.on('data', buf => client.decoder.push(new Uint8Array(buf)));
  proc.stdin.on('error', err => console.error(portName, err.message));
  client.close = async () => {
    if (proc.exitCode === null) {
      const done = once(proc, 'exit');
      proc.stdin.end();
      await done;
    }
  };
  return client;
}

const A = connectBoard(args.stationPort, stationSerial);
const B = connectBoard(args.collectorPort, collectorSerial);
const owned = new Set();

async function stopAll() {
  for (const u of owned) {
    try { if ((await u.sync()).active) await u.sync(0); } catch {}
  }
  for (const u of owned) {
    for (let i = 0; i < 35; i++) {
      try { if (!(await u.sync()).active) break; } catch {}
      await sleep(100);
    }
  }
  owned.clear();
}

let savedConfig = null;
try {
  await sleep(300);
  for (const [label, u] of [['Station', A], ['Collector', B]]) {
    const s = await u.sync();
    assert(!s.active && s.mounted && s.delta, `${label} not ready (active=${s.active}, mounted=${s.mounted})`);
  }
  let vision = {};
  try {
    vision = await A.vision();
    console.log(`Preflight OK · Station vision frames=${vision.frames ?? '?'} saved=${vision.savedName || vision.name || 'latest from sync'}`);
  } catch {
    console.log('Preflight OK · Station ready (no vision module active)');
  }

  savedConfig = await A.config();
  if (savedConfig.logging) {
    await A.setConfig({ ...savedConfig, logging: false });
  }

  await A.sync(1, -105, 0, false, false, false);
  owned.add(A);
  await sleep(400);
  const started = performance.now();
  console.log(`Starting FLRC sync (rateCap=${args.rateCap})...`);
  await B.sync(2, -105, args.rateCap, false, false, false);
  owned.add(B);

  let lastLog = '';
  let finalB = null;
  let lastCopied = 0;
  const copiedPaths = new Set();
  while (performance.now() - started < 125000) {
    await sleep(250);
    const [a, b] = await Promise.all([A.sync(), B.sync()]);
    const sec = ((performance.now() - started) / 1000).toFixed(1);
    if (b.copied > lastCopied && b.path) {
      copiedPaths.add(path.basename(b.path));
      lastCopied = b.copied;
    }
    const line = `sync ${sec}s phase=${a.phase}/${b.phase} copied=${b.copied} skipped=${b.skipped}/${b.total} bytes=${b.bytes} rssi=${b.rssi}dBm path=${b.path}`;
    if (line !== lastLog) {
      console.log(line);
      lastLog = line;
    }
    assert(a.phase !== 7 && b.phase !== 7, `Sync failed: errno A/B ${a.error}/${b.error}`);
    if (!a.active && !b.active) {
      assert.equal(a.phase, 6, `Unexpected station phase ${a.phase}`);
      assert.equal(b.phase, 6, `Unexpected collector phase ${b.phase}`);
      finalB = b;
      owned.clear();
      break;
    }
  }
  assert(finalB, 'Sync timed out after 125s');

  if (savedConfig && savedConfig.logging) {
    await A.setConfig(savedConfig);
    savedConfig = null;
  }

  const verifySet = new Set(args.verifyFiles);
  for (const name of copiedPaths) {
    if (/\.(jpg|jpeg|wav|json|csv)$/i.test(name)) verifySet.add(name);
  }
  const latestName = vision.savedName || vision.name || (finalB.path && /\.(jpg|jpeg|wav|json|csv)$/i.test(finalB.path) ? path.basename(finalB.path) : '');
  if (latestName) verifySet.add(latestName);
  assert(verifySet.size > 0, 'Fast Sync refused to pass without at least one artifact to byte-verify');

  const verifiedArtifacts = [];
  for (const name of verifySet) {
    console.log(`Verifying ${name} byte-for-byte over USB...`);
    const leftBlob = await A.download(name);
    const rightBlob = await B.download(name, undefined, undefined, true);
    const left = new Uint8Array(await leftBlob.arrayBuffer());
    const right = new Uint8Array(await rightBlob.arrayBuffer());
    assert.equal(left.length, right.length, `Size mismatch for ${name}: ${left.length} vs ${right.length}`);
    for (let i = 0; i < left.length; i++) {
      if (left[i] !== right[i]) {
        throw new Error(`Byte mismatch in ${name} at offset ${i}`);
      }
    }
    const hexCrc = crc32(left).toString(16).padStart(8, '0');
    console.log(`BYTE MATCH ${name} ${left.length} bytes CRC32 ${hexCrc}`);
    verifiedArtifacts.push({ name, bytes: left.length, crc32: hexCrc });
  }

  console.log('PASS changed ' + JSON.stringify({
    total: finalB.total,
    copied: finalB.copied,
    skipped: finalB.skipped,
    bytes: finalB.bytes,
    reused: finalB.reused,
    transferMs: finalB.transferMs,
    rssi: finalB.rssi,
    repairs: finalB.repairs,
    rateCap: args.rateCap,
    verifiedCount: verifiedArtifacts.length,
    verifiedArtifacts,
  }));
} finally {
  try {
    await stopAll();
  } finally {
    if (savedConfig && savedConfig.logging) {
      try { await A.setConfig(savedConfig); } catch {}
    }
    await Promise.all([A.close(), B.close()]);
  }
}
