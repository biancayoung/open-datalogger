#!/usr/bin/env node
// SPDX-License-Identifier: Apache-2.0
// Modular 100% wireless BLE Role A (Station, zero USB) + FLRC Role B (Collector USB) pickup.
// Mirrors new files from Station -> Collector over LR2021/FLRC, then pulls newly mirrored
// manifests and media from Collector A_MIRROR/DATA/ into --out-dir.
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { setTimeout as sleep } from 'node:timers/promises';
import { fileURLToPath, pathToFileURL } from 'node:url';
import path from 'node:path';
import fs from 'node:fs';

function parseArgs(argv) {
  const positional = [];
  const opts = {
    protocolDir: '',
    outDir: path.resolve(process.cwd(), 'synced-events'),
    stationBle: '',
    excludeBle: '',
    collectorSerial: '',
    rateCap: 1,
    downloadLimit: 6,
    syncTimeOnly: false,
    skipTimeSync: false,
  };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === '--protocol-dir') opts.protocolDir = argv[++i] || '';
    else if (a === '--out-dir') opts.outDir = path.resolve(argv[++i] || opts.outDir);
    else if (a === '--station-ble') opts.stationBle = (argv[++i] || '').trim();
    else if (a === '--exclude-ble') opts.excludeBle = (argv[++i] || '').trim().toUpperCase();
    else if (a === '--collector-serial') opts.collectorSerial = (argv[++i] || '').trim();
    else if (a === '--sync-time-only') opts.syncTimeOnly = true;
    else if (a === '--skip-time-sync') opts.skipTimeSync = true;
    else if (a === '--rate-cap') {
      const parsed = Number(argv[++i]);
      assert(Number.isInteger(parsed) && parsed >= 0 && parsed <= 4, '--rate-cap must be an integer 0..4');
      opts.rateCap = parsed;
    } else if (a === '--download-limit') {
      const parsed = Number(argv[++i]);
      if (Number.isInteger(parsed) && parsed >= 0) opts.downloadLimit = parsed;
    } else if (!a.startsWith('--')) {
      positional.push(a);
    }
  }
  return { collectorPort: positional[0], ...opts };
}

const args = parseArgs(process.argv.slice(2));
assert(
  args.syncTimeOnly || args.collectorPort,
  'Usage: node wireless_ble_sync.mjs <collectorPort> [--out-dir DIR] [--station-ble MAC] [--rate-cap 0..4] [--protocol-dir DIR] [--collector-serial ID] [--download-limit N] | --sync-time-only [--station-ble MAC]'
);

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
fs.mkdirSync(args.outDir, { recursive: true });

const candidates = [
  args.protocolDir,
  process.env.OPENLOGGER_PROTOCOL_DIR,
  path.resolve(scriptDir, '../protocol'),
].filter(Boolean);
const protocolDir = candidates.find(dir => fs.existsSync(path.join(dir, 'client.js')));
assert(protocolDir, 'Could not locate sdk/protocol/client.js (pass --protocol-dir or set OPENLOGGER_PROTOCOL_DIR)');

const { OlpClient } = await import(pathToFileURL(path.join(protocolDir, 'client.js')).href);
const { crc32 } = await import(pathToFileURL(path.join(protocolDir, 'olp.js')).href);

const serBridge = String.raw`
import sys, threading, serial
from serial.tools.list_ports import comports
port = sys.argv[1]
expected_serial = sys.argv[2] if len(sys.argv) > 2 else ""
if expected_serial:
    if not any(d.device == port and d.vid == 0x2886 and d.serial_number == expected_serial for d in comports()):
        raise SystemExit(f"Unexpected board on {port} (expected serial {expected_serial})")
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

const bleBridge = String.raw`
import sys, asyncio, threading, queue
from bleak import BleakClient, BleakScanner

TARGET = sys.argv[1].strip()
EXCLUDE = sys.argv[2].strip().upper() if len(sys.argv) > 2 else ""
RX = "4f4c0002-0001-4f4c-0001-4f4c00000001"
TX = "4f4c0003-0001-4f4c-0001-4f4c00000001"
SVC = "4f4c0001-0001-4f4c-0001-4f4c00000001"
q = queue.Queue()

def reader():
    while True:
        d = sys.stdin.buffer.read1(2048)
        if not d:
            q.put(None)
            break
        q.put(d)

threading.Thread(target=reader, daemon=True).start()

async def resolve_addr():
    if TARGET and TARGET.upper() != "AUTO":
        return TARGET
    sys.stderr.write("Scanning BLE for Station OPen_Data_Logger_main...\n")
    sys.stderr.flush()
    devs = await BleakScanner.discover(timeout=6.0, return_adv=True)
    matches = []
    for addr, (d, adv) in devs.items():
        nm = (d.name or adv.local_name or "").lower()
        uuids = [u.lower() for u in (adv.service_uuids or [])]
        if ("open_data_logger" in nm or SVC in uuids) and addr.upper() != EXCLUDE:
            matches.append((adv.rssi or -120, addr))
    if not matches:
        raise SystemExit("No wireless Station found over BLE (check power & XIAO MHF4 BLE antenna)")
    matches.sort(reverse=True)
    rssi, chosen = matches[0]
    sys.stderr.write(f"BLE_AUTO_SELECTED {chosen} ({rssi} dBm)\n")
    sys.stderr.flush()
    return chosen

async def main():
    addr = await resolve_addr()
    async with BleakClient(addr, timeout=15.0) as c:
        def on_tx(_, data):
            sys.stdout.buffer.write(bytes(data))
            sys.stdout.buffer.flush()
        await c.start_notify(TX, on_tx)
        sys.stderr.write(f"BLE_CONNECTED {addr}\n")
        sys.stderr.flush()
        while True:
            try:
                d = q.get_nowait()
            except queue.Empty:
                await asyncio.sleep(0.02)
                continue
            if d is None:
                break
            await c.write_gatt_char(RX, d, response=True)

asyncio.run(main())
`;

function connectProc(script, procArgs, readyToken = '') {
  const proc = spawn('python', ['-B', '-c', script, ...procArgs], {
    stdio: ['pipe', 'pipe', readyToken ? 'pipe' : 'inherit'],
    windowsHide: true,
  });
  const client = new OlpClient({ timeout: 8000, write: bytes => proc.stdin.write(bytes) });
  proc.stdout.on('data', buf => client.decoder.push(new Uint8Array(buf)));
  if (readyToken) {
    let errBuf = '';
    client.ready = new Promise((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error(`Timed out waiting for ${readyToken.trim()}`)), 25000);
      proc.stderr.on('data', chunk => {
        const text = chunk.toString('utf8');
        process.stderr.write(text);
        errBuf += text;
        if (errBuf.includes(readyToken)) {
          clearTimeout(timer);
          resolve();
        }
      });
      proc.once('exit', code => {
        clearTimeout(timer);
        reject(new Error(`BLE bridge exited before connecting (code ${code})`));
      });
    });
  }
  client.close = async () => {
    if (proc.exitCode === null) {
      const done = once(proc, 'exit');
      proc.stdin.end();
      await done;
    }
  };
  return client;
}

let B = null;
let collectorBleMac = args.excludeBle || '';
if (args.collectorPort) {
  B = connectProc(serBridge, [args.collectorPort, args.collectorSerial]);
  try {
    await sleep(300);
    const infoB = await B.info();
    const macMatch = infoB.match(/BLE:\s*([0-9A-Fa-f:]{17})/);
    if (macMatch) collectorBleMac = macMatch[1].toUpperCase();
    if (!args.syncTimeOnly) {
      const sb0 = await B.sync();
      assert(!sb0.active && sb0.mounted && sb0.delta, `Collector not ready (active=${sb0.active}, mounted=${sb0.mounted})`);
      console.log(`Collector ${args.collectorPort} ready (BLE=${collectorBleMac || 'unknown'})`);
    } else {
      await B.close();
      B = null;
    }
  } catch (err) {
    if (B) await B.close();
    if (!args.syncTimeOnly) throw err;
    B = null;
  }
}

const A = connectProc(bleBridge, [args.stationBle || 'AUTO', collectorBleMac], 'BLE_CONNECTED ');
const owned = new Set();

async function stopAll() {
  for (const u of owned) {
    try { if ((await u.sync()).active) await u.sync(0); } catch {}
  }
  owned.clear();
}

try {
  await A.ready;
  await sleep(300);

  let bleTime = null;
  if (!args.skipTimeSync) {
    try {
      bleTime = await A.setTime();
      console.log(`Station UTC clock synced over BLE · boot_id=${bleTime.bootId} utc=${bleTime.utcEpochS} tz=${bleTime.tzOffsetMin}m synced=${bleTime.synced}`);
    } catch (err) {
      if (args.syncTimeOnly) throw err;
      console.log(`WARN BLE OLP_SET_TIME skipped: ${err.message}`);
    }
  }

  if (args.syncTimeOnly) {
    let ctrl = null;
    try { ctrl = await A.control(); } catch {}
    console.log('PASS ble-time ' + JSON.stringify({
      time: bleTime,
      control: ctrl ? {
        battery_mv: ctrl.batteryMv,
        battery_pct: ctrl.batteryPercent,
        battery_pct_uncalibrated: true,
        charge_state: ctrl.chargeState,
      } : null,
    }));
  } else {
    try {
      const v = await A.vision();
      console.log(`Wireless Station ready · Grove=${v.id || 'present'} frames=${v.frames ?? '?'} latest=${v.filename || 'none'} err=${v.error}`);
    } catch {
      console.log('Wireless Station ready over BLE');
    }
    const sa0 = await A.sync();
    if (sa0.active) {
      console.log('Station had an active sync session; stopping it first...');
      await A.sync(0);
      await sleep(400);
    }
    const sa1 = sa0.active ? await A.sync() : sa0;
    assert(!sa1.active && sa1.mounted && sa1.delta, `Wireless Station not ready (active=${sa1.active}, mounted=${sa1.mounted})`);

    await A.sync(1, -105, 0, false, false, false);
    owned.add(A);
    console.log('Station Role A started over unbonded BLE (zero USB on Station)');
    await sleep(400);
    const started = performance.now();
    await B.sync(2, -105, args.rateCap, false, false, false);
    owned.add(B);
    console.log(`Collector Role B started on ${args.collectorPort} (rateCap=${args.rateCap}) · BLE silent during FLRC`);

    let lastLog = '';
    let lastCopied = 0;
    let finalB = null;
    const copiedManifests = [];
    while (performance.now() - started < 600000) {
      await sleep(1000);
      // Poll Collector over USB only so Station's 2.4 GHz BLE radio stays quiet during 2.4 GHz FLRC TX.
      const b = await B.sync();
      const sec = ((performance.now() - started) / 1000).toFixed(1);
      if (b.copied > lastCopied && b.path) {
        const base = path.basename(b.path);
        if (/\.json$/i.test(base) && !copiedManifests.includes(base)) {
          copiedManifests.push(base);
        }
        lastCopied = b.copied;
      }
      const line = `wireless-sync ${sec}s phase=B:${b.phase} copied=${b.copied} skipped=${b.skipped}/${b.total} bytes=${b.bytes} rssi=${b.rssi}dBm cap=${args.rateCap} path=${b.path}`;
      if (line !== lastLog) {
        console.log(line);
        lastLog = line;
      }
      assert(b.phase !== 7, `Wireless sync failed on Collector: errno=${b.error}`);
      if (!b.active) {
        assert.equal(b.phase, 6, `Unexpected collector phase ${b.phase}`);
        finalB = b;
        owned.clear();
        break;
      }
    }
    assert(finalB, 'Wireless sync timed out after 600s');

    const toDownload = copiedManifests.slice(-args.downloadLimit);
    const pulled = [];
    for (const name of toDownload) {
      try {
        const blob = await B.download(name, undefined, undefined, true);
        const buf = Buffer.from(await blob.arrayBuffer());
        fs.writeFileSync(path.join(args.outDir, name), buf);
        const manifest = JSON.parse(buf.toString('utf8'));
        const img = manifest.image_filename;
        if (img) {
          const ib = await B.download(img, undefined, undefined, true);
          fs.writeFileSync(path.join(args.outDir, img), Buffer.from(await ib.arrayBuffer()));
        }
        pulled.push({ name, image: img || null, crc32: crc32(new Uint8Array(buf)).toString(16).padStart(8, '0') });
        console.log(`PULLED ${name}${img ? ' + ' + img : ''} -> ${args.outDir}`);
      } catch (e) {
        console.log(`WARN could not pull ${name}: ${e.message}`);
      }
    }

    console.log('PASS wireless ' + JSON.stringify({
      total: finalB.total,
      copied: finalB.copied,
      skipped: finalB.skipped,
      bytes: finalB.bytes,
      reused: finalB.reused,
      rssi: finalB.rssi,
      rateCap: args.rateCap,
      outDir: args.outDir,
      bleTimeSynced: Boolean(bleTime && bleTime.synced),
      stationBootId: bleTime ? bleTime.bootId : null,
      pulledCount: pulled.length,
      pulled,
    }));
  }
} finally {
  try { await stopAll(); } finally {
    await Promise.all([A.close(), B ? B.close() : Promise.resolve()]);
  }
}
