import { formatBytes } from './olp.js';

// One panel and one state machine for USB, Web Bluetooth and the Android WebView.
export function attachFeatures({ control, renderControl, busy, log, toast, saved, setSyncLock }) {
  const get = id => document.getElementById(id);
  const host = get('extensions');
  host.innerHTML = `
  <section class="panel feature-camera" id="camera">
    <div class="panel-title"><div><div class="eyebrow">J5 · VISION AI V2</div><h2>摄像头</h2></div><span class="tag" id="camTag">未连接</span></div>
    <div class="vision-view">
      <div class="pose-readout"><span>伸指数量</span><strong id="fingerCount">—</strong><span id="fingerHint">等待数据</span></div>
      <canvas id="handCanvas" width="360" height="270" aria-label="手部关键点"></canvas>
    </div>
    <div class="finger-strip" aria-label="伸直的手指">${['拇指','食指','中指','无名指','小指'].map(n => '<span>'+n+'</span>').join('')}</div>
    <p class="hint" id="camHint">连接后读取手部关键点和摄像头状态。</p>
    <div class="actions compact-actions"><button class="btn" id="cameraToggle" disabled>启用相机</button>
      <button class="btn primary" id="takePhoto" disabled>拍照预览</button><button class="btn" id="storePhoto" disabled>拍照存 SD</button></div>
    <p class="hint" id="photoStatus" role="status"></p>
    <figure class="shot" id="photoPanel" hidden><div id="photoViewport"></div>
      <figcaption><span id="photoDetails"></span><button class="btn small" id="savePhoto">保存到本机</button></figcaption></figure>
  </section>
  <section class="panel feature-sync" id="proximity">
    <div class="panel-title"><div><div class="eyebrow" id="syncMedium">双机传输 · SITE_A</div><h2>SD 卡增量同步</h2></div><span class="tag" id="syncTag">未连接</span></div>
    <p class="hint" id="syncHint">连接后读取记录器支持的传输方式。</p>
    <div class="sync-route">
      <div><b>A · 发送端</b><small>SD 卡文件</small></div>
      <svg width="44" height="22" viewBox="0 0 44 22" aria-hidden="true"><path d="M3 11H40M32 3L40 11L32 19" fill="none" stroke="currentColor" stroke-width="2.2"/></svg>
      <div><b>B · 接收端</b><small>A_MIRROR</small></div>
    </div>
    <div class="sync-threshold"><label for="syncThreshold">发现门限</label><input type="range" id="syncThreshold" min="-120" max="-10" value="-105" step="1" disabled><output id="syncThresholdText" for="syncThreshold">−105 dBm</output></div>
    <div class="sync-limit"><label for="syncCap">B 端速率上限</label>
      <select id="syncCap" class="select" disabled><option value="0">自动 · 最高 2.6 Mbps</option>
        <option value="3">1.3 Mbps</option><option value="2">650 kbps</option><option value="1">260 kbps</option></select></div>
    <div class="sync-limit" id="syncVerifyRow" hidden><label for="syncVerify">B 端校验</label>
      <select class="select" id="syncVerify" disabled>
        <option value="stream">快速 · 整文件 CRC32</option>
        <option value="disk">严格 · 写卡后回读</option>
      </select></div>
    <div class="actions compact-actions"><button class="btn" id="syncA" disabled>作为 A 发送</button><button class="btn primary" id="syncB" disabled>作为 B 接收</button>
      <button class="btn" id="syncBench" disabled>全量测速</button>
      <button class="btn" id="syncStop" disabled hidden>停止传输</button></div>
    <div class="sync-speed" id="syncSpeed" hidden>
      <div><small>FLRC 文件档位</small><b id="syncRate">—</b></div>
      <div><small>原文件均速</small><b id="syncSpeedValue">—</b></div>
      <div><small>补包请求</small><b id="syncRepair">—</b></div>
    </div>
    <p class="hint" id="syncAdapt" hidden></p>
    <div class="sync-delta" id="syncDelta" hidden>
      <div><small>新增及修复</small><b id="deltaNet">—</b></div>
      <div><small>复用镜像</small><b id="deltaOld">—</b></div>
      <div><small>断点恢复</small><b id="deltaResume">—</b></div>
    </div>
    <p class="hint" id="deltaState" hidden></p>
    <p class="hint" id="deltaTime" hidden></p>
    <div id="linkTiming" class="link-timing" hidden>
      <div class="link-times">
        <div><small>文件传输</small><b id="linkData">—</b></div>
        <div><small id="linkLocalTitle">接收端用时</small><b id="linkLocal">—</b></div>
        <div><small>链路总时长</small><b id="linkBoth">—</b></div>
      </div>
      <div id="packSummary" class="pack-summary" hidden>
        <div><small>压缩前</small><b id="packInput">—</b></div>
        <div><small>编码后</small><b id="packOutput">—</b></div>
        <div><small>净载荷节省</small><b id="packGain">—</b></div>
      </div>
      <p class="hint" id="packNote" hidden></p>
      <div id="linkSteps" class="link-steps"></div>
      <p class="hint" id="linkNote"></p>
    </div>
    <div class="sync-stats"><span>LoRa <b id="syncRssi">—</b></span><span><span id="syncCopiedLabel">已更新</span> <b id="syncCopied">—</b></span><span>已跳过 <b id="syncSkipped">—</b></span></div>
    <p class="hint" id="syncPackets" hidden></p>
    <p class="hint" id="syncWindow" hidden></p>
    <progress id="syncProgress" max="1" value="0" hidden aria-label="当前文件传输进度"></progress>
    <p class="hint" id="syncDetail" role="status">连接后查看 SD 卡和传输状态。</p>
    <div class="sd-test" id="sdPanel" hidden>
      <div class="flex-sd"><h3>本机 SD 卡测速</h3><span class="tag" id="sdTag">就绪</span></div>
      <p class="hint">独立测试连续写入与读回。使用临时文件，每 256 KiB 同步一次。</p>
      <div class="flex-sd">
        <label for="sdSize">测试大小</label>
        <select class="select" id="sdSize"><option value="1">1 MiB</option><option value="4">4 MiB</option><option value="8">8 MiB</option></select>
        <button class="btn" id="sdStart" disabled>开始测速</button>
        <button class="btn" id="sdStop" hidden>停止测速</button>
      </div>
      <progress id="sdProgress" max="1" value="0" hidden aria-label="SD 卡独立测速进度"></progress>
      <div class="sd-metrics" id="sdMetrics" hidden>
        <div><small>写入含同步</small><strong id="sdWriteSpeed">—</strong></div>
        <div><small>读取</small><strong id="sdReadSpeed">—</strong></div>
      </div>
      <p class="hint" id="sdDetail" role="status"></p>
    </div>
  </section>
  <dialog class="control-dialog" id="extensionDialog"><h2 id="extensionTitle"></h2><p id="extensionNote"></p>
    <form method="dialog" class="actions compact-actions"><button class="btn" value="cancel" autofocus>取消</button><button class="btn primary" value="ok">确认</button></form></dialog>`;

  const phases = ['未启动','LoRa 搜寻','确认 FLRC','LoRa 握手','同步清单','传输文件','已完成','传输失败','已停止','正在停止'];
  const rateNames = ['—','260 kbps','650 kbps','1.3 Mbps','2.6 Mbps'];
  const reasons = ['','确认控制链路','起始档','链路稳定升速','信号变弱降速','丢包降速','上限调整'];
  const packetCount = count => count === 65535 ? '≥65535' : String(count);
  let session, generation = 0, timer, task = false, polling = false, simulation = false;
  let timing, sd;
  const durationText = ms => {
    if (ms == null) return '—';
    if (ms < 60000) return (ms/1000).toFixed(2) + ' 秒';
    const sec = Math.floor(ms/1000);
    return [Math.floor(sec/3600),Math.floor(sec/60)%60,sec%60].map(x=>String(x).padStart(2,'0')).join(':');
  };
  function renderTiming(s) {
    const t = timing;
    const show = !!(s?.timed && s.role && t && s.role===t.role && s.active===t.active);
    get('linkTiming').hidden = !show;
    if (!show) return;
    const receiving = t.role === 2;
    get('linkLocalTitle').textContent = receiving ? '接收端用时' : '发送端用时';
    get('linkData').textContent = receiving ? durationText(t.transferMs) : '见接收端';
    get('linkLocal').textContent = durationText(t.elapsedMs);
    get('linkBoth').textContent = !t.active && t.confirmed ? durationText(t.linkMs) : t.active ? '计时中' : '未确认';
    const consistent = receiving && s.packing && t.encodedBytes != null && t.bytes > 0 &&
      t.encodedBytes <= t.bytes && (!t.active ? t.phase === 6 : true);
    get('packSummary').hidden = get('packNote').hidden = !consistent;
    if (consistent) {
      get('packInput').textContent = formatBytes(t.bytes);
      get('packOutput').textContent = formatBytes(t.encodedBytes);
      get('packGain').textContent = ((1 - t.encodedBytes / t.bytes) * 100).toFixed(1) + '%';
      const mode = t.rawTest ? '原样对照测速' : t.packedBlocks ?
        'LZ4 无损压缩 ' + t.packedBlocks + ' 块' : '本轮按原样传输';
      get('packNote').textContent = mode + '。均速按原文件字节计算，编码后字节不含包头及补包。';
    }
    const steps = get('linkSteps');
    steps.replaceChildren();
    if (receiving && !t.active && t.phase===6) {
      const parts = [['发现握手',t.discoveryMs],['清单',t.manifestMs],['数据',t.transferMs],
        [s.streamCrc ? '写卡确认与发布' : '回读与发布',t.verifyMs],['比对等',t.otherMs],['收尾',t.finishMs]];
      const rail = document.createElement('div');
      rail.className = 'time-rail';
      const legend = document.createElement('div');
      legend.className = 'time-legend';
      for (const [label,ms] of parts) {
        const seg = document.createElement('span');
        seg.style.width = ms*100/Math.max(1,t.elapsedMs)+'%';
        const key = document.createElement('span');
        key.textContent = label + ' ' + durationText(ms);
        seg.title = key.textContent;
        rail.append(seg); legend.append(key);
      }
      steps.append(rail, legend);
    }
    get('linkNote').textContent = t.active ? '两端完成确认后显示总时长，包含先启动一端的等待。' :
      t.confirmed ? '两端交换计时估算总时长，包含先启动一端的等待。' :
      '未收到对端结束计时，仅显示本机用时。';
    if (t.usedUncoded) get('linkNote').textContent += ' 本轮强信号下启用了免纠错高速帧，补包使用 3/4 纠错。';
  }
  let vision, sync, lastSync = 0, preview, unsupported = false;
  let syncPending = false, syncStale = false;
  const canvas = get('handCanvas');
  const ctx = canvas.getContext('2d');
  const fingers = [...host.querySelectorAll('.finger-strip span')];

  function draw(points, mask) {
    ctx.clearRect(0, 0, 360, 270);
    ctx.fillStyle = '#32514c';
    for (let y = 15; y < 270; y += 30) for (let x = 15; x < 360; x += 30) ctx.fillRect(x,y,2,2);
    if (points.length !== 21) {
      ctx.strokeStyle = '#6d9089'; ctx.lineWidth = 3;
      for (const [x,y,s,t] of [[92,52,1,1],[268,52,-1,1],[92,218,1,-1],[268,218,-1,-1]]) {
        ctx.beginPath(); ctx.moveTo(x+28*s,y); ctx.lineTo(x,y); ctx.lineTo(x,y+28*t); ctx.stroke();
      }
      return;
    }
    const xy = points.map(([x,y]) => [180 + (128-x)*.92, 135 + (y-128)*.92]);
    for (let i = 0; i < 5; i++) {
      const color = mask & (1 << i) ? '#c1ee69' : '#8bb4ae';
      ctx.lineCap = 'round'; ctx.lineWidth = 4; ctx.strokeStyle = color; ctx.fillStyle = color;
      ctx.beginPath(); ctx.moveTo(...xy[0]);
      for (let j = 1; j <= 4; j++) ctx.lineTo(...xy[4*i+j]);
      ctx.stroke();
      for (let j = 1; j <= 4; j++) {
        ctx.beginPath(); ctx.arc(...xy[4*i+j],j===4 ? 7 : 5,0,Math.PI*2); ctx.fill();
      }
    }
  }

  function renderSD(s, enabled) {
    const ready = !!s?.sdTiming;
    get('sdPanel').hidden = !ready;
    if (!ready) return;
    const running = !!(s.sdActive || sd?.active);
    get('sdTag').textContent = ['就绪','准备中','写入中','读回中','已校验','失败','已停止'][sd?.phase || 0];
    get('sdSize').disabled = get('sdStart').disabled = !enabled || running;
    get('sdStart').hidden = running;
    get('sdStop').hidden = !running;
    get('sdStop').disabled = task || !running;
    const progress = get('sdProgress');
    progress.hidden = !running;
    progress.value = sd?.size ? (sd.readBytes + sd.writtenBytes)/(2*sd.size) : 0;
    get('sdMetrics').hidden = !sd || sd.phase !== 4;
    const detail = get('sdDetail');
    if (running) {
      if (sd?.size) get('sdSize').value = String(sd.size / 1048576);
      detail.textContent = sd?.size ? '已写 ' + formatBytes(sd.writtenBytes) + ' · 已读 ' + formatBytes(sd.readBytes) +
        ' · ' + durationText(sd.elapsedMs) : '正在准备测速文件…';
    } else if (sd?.phase === 4) {
      const speed = ms => ms ? (sd.size / 1.024 / ms).toFixed(1) + ' KiB/s' : '—';
      get('sdWriteSpeed').textContent = speed(sd.writeMs + sd.syncMs);
      get('sdReadSpeed').textContent = speed(sd.readMs);
      detail.textContent = [formatBytes(sd.size), sd.reserved ? '连续预分配 ' + durationText(sd.allocMs) : '已回退至普通分配',
        '写入 ' + durationText(sd.writeMs), '同步 ' + sd.syncs + ' 次 ' + durationText(sd.syncMs),
        '读回 ' + durationText(sd.readMs), '总计 ' + durationText(sd.elapsedMs),
        'CRC32 ' + sd.crc.toString(16).padStart(8,'0').toUpperCase(), '临时文件已清理'].join(' · ');
    } else if (sd?.phase === 5) detail.textContent = '测速失败，错误码 ' + sd.error + '。请检查存储卡和剩余空间。';
    else if (sd?.phase === 6) detail.textContent = '已停止，临时文件已清理。';
    else detail.textContent = s.active ? '请等待双机同步结束。' : '写入速度包含同步用时。读取速度只计读卡时间。';
  }

  function render() {
    const v = vision, s = sync, c = control();
    const linked = !!session && !unsupported;
    const canAct = linked && !task && !busy();
    const armed = !!s?.active;
    const testing = !!(s?.sdActive || sd?.active);
    const locked = armed || syncPending || testing;
    const legacy = !!s && !s.delta;
    const radio = s?.delta && s.supported;
    setSyncLock(locked);
    const fresh = v?.enabled && v.present && !v.error && v.age < 3000 && v.hand && c.groveVoltage === 2 && c.powerMode === 0;
    const number = fresh && v.fingers >= 0 && v.fingers <= 5;
    const rail = c.groveVoltage === 2;
    const active = c.powerMode === 0;
    renderSD(s, canAct && active && s?.mounted && !armed && !syncPending && !v?.busy && !syncStale);
    get('camTag').textContent = simulation ? '演示' : unsupported ? '需升级固件' : !v ? (session ? '连接中' : '未连接') :
      !v.supported ? '未开放 5 V' : !v.enabled ? '已暂停' : !active ? '低功耗' : !rail ? '等待 5 V' :
      v.busy ? '正在拍照' : !v.present ? '搜索 0x62' : v.error ? '推理异常' : '已连接';
    get('fingerCount').textContent = number ? String(v.fingers) : '—';
    get('fingerHint').textContent = !fresh ? '等待手部数据' : number ? '手部得分 ' + v.score :
      ({'-1':'未检测到手','-2':'正在确认','-3':'请露出完整手掌','-4':'请只伸出一只手'})[v.fingers] || '等待数据';
    fingers.forEach((e,i) => e.classList.toggle('extended',!!(fresh && (v.mask & (1 << i)))));
    draw(fresh ? v.points : [], fresh ? v.mask : 0);
    get('camHint').textContent = simulation ? '演示预览，不采集图像。' : unsupported ? '请烧录带摄像头和同步功能的主固件。' :
      !v ? '连接后读取相机状态。' : !v.supported ? '当前固件保持 3.3 V 档，摄像头需 J4 已隔离的 5 V 版固件。' :
      !active ? '请先切回活动模式。' : !rail ? '启用前确认 J5 为 5 V 摄像头，温湿度传感器请使用 3.3 V。' :
      !v.enabled ? '相机采集已暂停，J5 电压档未改变。' : v.present ?
      'ID ' + v.id + ' · 400 kHz · ' + v.frames + ' 帧' + (v.error ? ' · 推理错误 ' + v.error : v.hand ? ' · 单手 0～5' : ' · 其他模型') :
      '检查 J5 连接，正在重试。' + (v.error ? ' 错误码 ' + v.error : '');
    get('cameraToggle').disabled = !canAct || !v?.supported || !active || v.busy || (locked && !rail);
    get('cameraToggle').textContent = v?.enabled && rail ? '暂停相机' : rail ? '启用相机' : '5 V 启用相机';
    get('takePhoto').disabled = !canAct || !v?.enabled || !v.present || !rail || !active || v.busy;
    get('storePhoto').disabled = get('takePhoto').disabled || !s?.mounted || locked || syncStale;
    get('syncMedium').textContent = s?.delta ? '2.4 GHz LoRa + FLRC · SITE_A' : '双机传输 · SITE_A';
    get('syncHint').textContent = legacy || unsupported ? '设备固件与当前同步协议不兼容，已禁用传输操作。' :
      radio || simulation ? 'LoRa 远距离发现，FLRC 传文件。先在 A 开启发送，再由 B 接收。门限越低，越容易从远处触发。' :
      '连接后读取记录器支持的传输方式。';
    get('syncTag').textContent = simulation ? '演示' : unsupported || legacy ? '需升级固件' :
      syncStale ? '状态待刷新' : !s ? (session ? '读取中' : '未连接') : !s.supported ? '不可用' :
      (s.role ? (s.role===1 ? 'A · ' : 'B · ') : '') + phases[s.phase];
    get('syncStop').hidden = !armed || !radio;
    get('syncStop').disabled = !session || task || !radio || !armed || s.phase === 9;
    for (const id of ['syncA','syncB','syncBench','syncThreshold']) {
      get(id).disabled = !canAct || !radio || syncStale || !s.mounted || !active || locked || v?.busy;
      if (id !== 'syncThreshold') get(id).hidden = armed && !!radio;
    }
    if (armed && radio && Number(get('syncThreshold').value) !== s.threshold) get('syncThreshold').value = s.threshold;
    get('syncThresholdText').textContent = get('syncThreshold').value + ' dBm';
    get('syncRssi').textContent = !radio || s.rssi == null ? '—' : s.rssi + ' dBm';
    const receiver = !!radio && s.role === 2;
    if (receiver && s.benchmark) get('syncTag').textContent = '测速 · ' + phases[s.phase];
    const verify = get('syncVerify');
    get('syncVerifyRow').hidden = !radio || !s.canStreamCrc;
    verify.disabled = get('syncB').disabled || !s?.canStreamCrc;
    if (armed && receiver) verify.value = s.streamCrc ? 'stream' : 'disk';
    const cap = get('syncCap');
    cap.disabled = testing || !canAct || !radio || syncStale || !active || !s.mounted || syncPending ||
      (armed && (!receiver || s.phase === 9));
    if (armed && receiver && !task && Number(cap.value) !== s.cap) cap.value = String(s.cap === 4 ? 0 : s.cap);
    get('syncSpeed').hidden = get('syncAdapt').hidden = !radio || !s.role;
    if (radio && s.role) {
      get('syncRate').textContent = rateNames[s.rate];
      get('syncSpeedValue').textContent = receiver ?
        (s.transferMs ? (s.transferBytes / 1.024 / s.transferMs).toFixed(2) + ' KiB/s' : '—') : '见接收端';
      get('syncRepair').textContent = String(s.repairs);
      const history = rateNames.filter((_,i) => i && (s.seenRates & (1 << (i-1))));
      get('syncAdapt').textContent = s.rate ?
        ['FLRC ' + (s.signal == null ? '—' : s.signal + ' dBm'), '调速 ' + s.changes + ' 次',
         '降速 ' + s.down + ' 次', reasons[s.reason]].filter(Boolean).join(' · ') +
        (history.length > 1 ? '。已用档位 ' + history.join(' / ') : '') :
        '等待双方通过 LoRa 发现和信号检查。';
    }
    get('syncDelta').hidden = get('deltaState').hidden = get('deltaTime').hidden = !receiver;
    if (receiver) {
      get('deltaNet').textContent = formatBytes(s.transferBytes);
      get('deltaOld').textContent = formatBytes(s.reused);
      get('deltaResume').textContent = formatBytes(s.resumed);
      const stages = ['','核对本地数据','接收并写卡',s.streamCrc ? '确认文件长度' : '回读校验','更新镜像'];
      const summary = ['已校验 ' + s.blocks + ' 块','修复 ' + s.corrected + ' 块','双缓冲 ' + s.pipeline + ' 次'];
      if (s.stage && s.active) summary.unshift(stages[s.stage]);
      summary.push(s.streamCrc ? '整文件 CRC32 · 快速校验' : '整文件 CRC32 · 严格回读');
      if (s.checkpoint && s.stage && s.phase !== 6) summary.push('当前文件已确认 ' + formatBytes(s.checkpoint));
      get('deltaState').textContent = summary.join(' · ');
      const seconds = s.elapsedMs / 1000;
      const duration = seconds < 60 ? seconds.toFixed(2) + ' 秒' :
        Math.floor(seconds / 60) + ' 分 ' + Math.floor(seconds % 60) + ' 秒';
      get('deltaTime').textContent = '本轮用时 ' + duration + ' · 含发现与校验的均速 ' +
        (seconds && s.transferBytes ? (s.transferBytes / 1024 / seconds).toFixed(2) + ' KiB/s' : '—');
    }
    renderTiming(s);
    get('syncCopiedLabel').textContent = receiver && s.benchmark ? '已测' : '已更新';
    get('syncCopied').textContent = radio && s.role === 2 ? s.copied : '—';
    get('syncSkipped').textContent = radio && s.role === 2 ? s.skipped : '—';
    get('syncPackets').hidden = !radio || !s.role;
    get('syncPackets').textContent = radio && s.role ?
      '发送 ' + packetCount(s.txPackets) + ' 包 · 接收 ' + packetCount(s.rxPackets) +
      ' 包（LoRa ' + packetCount(s.loraRx) + ' / FLRC ' + packetCount(s.flrcRx) + '）' : '';
    const windowInfo = get('syncWindow');
    windowInfo.hidden = !radio || !s?.windowSlots;
    if (!windowInfo.hidden) {
      const summary = ['本次最大窗口 ' + s.windowSlots + ' 帧'];
      if (!s.active && s.txIrq) summary.push('TX_DONE 中断');
      if (!s.active && timing?.burst && timing.role === s.role && timing.elapsedMs === s.elapsedMs) {
        const p = timing.burst;
        if (receiver) {
          summary.push('数据请求 ' + p.requests + ' 次', '合并补包与新数据 ' + p.mixed + ' 次');
        }
        summary.push('等待 SD ' + durationText(p.sdWaitMs));
        const io = timing.io;
        if (io) {
          if (io.readBytes) summary.push('读卡 ' + durationText(io.readMs));
          if (io.writtenBytes) summary.push('写卡 ' + durationText(io.writeMs), '同步 ' + io.syncs + ' 次 ' +
            durationText(io.syncMs), '连续预分配 ' + io.reserved + ' 个文件 ' + durationText(io.allocMs),
            '分配回退 ' + io.fallback + ' 次', '断点记录 ' + durationText(io.cursorMs));
          summary.push('读写与无线可重叠');
        }
      }
      windowInfo.textContent = summary.join(' · ');
    }
    get('syncProgress').hidden = !radio || !s.size || ![4,5].includes(s.phase);
    get('syncProgress').value = s?.size ? s.offset / s.size : 0;
    let detail = '连接后查看 SD 卡和传输状态。';
    if (simulation) detail = '演示预览不会启动无线传输。';
    else if (unsupported || legacy) detail = '请将两台记录器升级至支持新同步协议的主固件（0.7.0 或更高版本）。';
    else if (syncStale) detail = '无法刷新同步状态，正在重试。请保持设备供电。';
    else if (testing) detail = '本机 SD 卡测速中，已暂停双机同步。';
    else if (s) {
      if (!s.supported) detail = 'LR2021 不可用，请检查模块和供电。';
      else if (!s.mounted) detail = '请插入并挂载 FAT 格式的 SD 卡。';
      else if (!active) detail = '请先切回活动模式。';
      else if (s.phase === 6 && s.benchmark) detail = '测速已完成，实传 ' + formatBytes(s.bytes) + '。临时文件已清理，正常镜像未更新。';
      else if (s.phase === 6) detail = s.role === 2 ? '已校验 ' + s.total + ' 个文件，新增及修复 ' + formatBytes(s.bytes) + '，保存在 A_MIRROR。' : '接收端已完成校验，本次共享已关闭。';
      else if (s.phase === 8) detail = '已停止，原镜像保留。再次开启同一对设备，校验后从可用断点继续。';
      else if (s.phase === 7) detail = '错误码 ' + s.error + '。请检查天线、对端角色、信号和两端 SD 卡，再重试。';
      else if (armed && s.phase === 9) detail = '正在结束本次同步，请保持设备供电。';
      else if (armed && s.phase === 2) detail = '已发现对端，正在确认 FLRC 双向链路。';
      else if (armed && s.remaining) detail = '剩余 ' + s.remaining + ' 秒 · ' + (s.error === 34 ? '信号偏弱或波动过大，请检查天线、距离和门限。' :
        !s.rxPackets ? 'LoRa 搜寻中，请检查对端角色、天线和固件版本。' : '正在重试，FLRC 就绪后同步一次。');
      else if (armed && s.path) detail = s.path + ' · ' + formatBytes(s.offset) + ' / ' + formatBytes(s.size) + ' · 同步中暂停写卡';
      else if (armed) detail = phases[s.phase] + '，同步期间暂停其他写卡操作。';
      else detail = '等待上限 3 分钟。再次同步时，B 自动核对已存内容，续传未完成部分。';
    }
    get('syncDetail').textContent = detail;
  }

  async function poll(id) {
    if (id !== generation || !session || unsupported) return;
    if (!task && !busy() && !polling && !document.hidden) {
      polling = true;
      try {
        const v = await session.vision();
        if (id !== generation || task) return;
        vision = v;
        if (!sync || Date.now() - lastSync > (sync.active || sync.sdActive || sd?.active ? 550 : 1800)) {
          const s = await session.sync();
          if (id !== generation || task) return;
          if (s.sdTiming && (!sd || s.sdActive || sd.active)) {
            const next = await session.sdBench();
            if (id !== generation || task) return;
            sd = next;
            s.sdActive = next.active;
          }
          let times;
          if (s.timed && s.role && session.syncTiming) {
            if (!s.active && timing && !timing.active && timing.role === s.role &&
                timing.phase === s.phase && timing.elapsedMs === s.elapsedMs) times = timing;
            else times = await session.syncTiming(s.packing, s.burstTiming && !s.active, s.sdTiming && !s.active).catch(() => null);
            if (id !== generation || task) return;
          }
          timing = times;
          sync = s;
          syncStale = false;
          lastSync = Date.now();
        }
      } catch (e) {
        if (id === generation) {
          vision = null;
          if (e.code === 'OLP_DEVICE_ERROR' && e.deviceError === 2) unsupported = true;
          else syncStale = true;
        }
      } finally {
        if (id === generation) { polling = false; render(); }
      }
    }
  }

  async function act(work) {
    if (!session || task || simulation) return;
    const id = generation, link = session;
    task = true; render();
    try {
      await work(link, () => id === generation);
    } catch (e) {
      if (id !== generation) { return; }
      log(e.message, true); toast(e.message);
    } finally {
      if (id === generation) { task = false; lastSync = 0; render(); }
    }
  }

  const dialog = get('extensionDialog');
  let confirmed = null;
  function confirmAction(title, note, action) {
    get('extensionTitle').textContent = title;
    get('extensionNote').textContent = note;
    confirmed = action;
    dialog.returnValue = '';
    dialog.showModal();
  }
  dialog.addEventListener('close', () => {
    const action = confirmed;
    confirmed = null;
    if (dialog.returnValue === 'ok' && action) act(action);
  });
  get('cameraToggle').onclick = () => {
    const start = async (link, valid) => {
      if (control().groveVoltage !== 2) {
        const next = await link.setControl(2, 2);
        if (!valid()) return;
        renderControl(next);
      }
      const v = await link.vision(1);
      if (valid()) vision = v;
    };
    if (control().groveVoltage !== 2) {
      confirmAction('将 J5 切换到 5 V 并启用相机？', '请确认 J4 已隔离且空置，J5 已连接 Vision AI V2。请勿将 3.3 V 传感器接到此供电档。', start);
    } else if (!vision?.enabled) act(start);
    else act(async (link, valid) => {
      const v = await link.vision(0);
      if (valid()) vision = v;
    });
  };
  function resetImage() {
    if (preview) URL.revokeObjectURL(preview.url);
    preview = null;
    get('photoViewport').replaceChildren();
    get('photoPanel').hidden = true;
    get('photoStatus').textContent = '';
  }
  function shoot(store) {
    act(async (link, valid) => {
      resetImage();
      get('photoStatus').textContent = '正在拍照…';
      const { state, blob } = await link.capturePhoto(store, (got,total) => {
        if (valid()) get('photoStatus').textContent = '接收照片 ' + Math.floor(100 * got / total) + '%';
      }, valid).catch(error => {
        if (valid()) get('photoStatus').textContent = error.message;
        throw error;
      });
      if (!valid()) return;
      const url = URL.createObjectURL(blob);
      const img = new Image();
      img.id = 'photoPreview'; img.alt = '本次拍摄的 JPEG';
      img.src = url;
      try { await img.decode(); } catch { URL.revokeObjectURL(url); throw new Error('JPEG 无法解码'); }
      if (!valid()) { URL.revokeObjectURL(url); return; }
      const name = state.filename || 'J5-' + Date.now() + '.jpg';
      preview = { url, name, blob };
      get('photoDetails').textContent = img.naturalWidth + ' × ' + img.naturalHeight + ' · ' + formatBytes(blob.size);
      get('photoViewport').replaceChildren(img);
      get('photoPanel').hidden = false;
      get('photoStatus').textContent = state.saveError ? '照片已收到，写卡失败 ' + state.saveError :
        state.saved ? '已保存至 /DATA/' + name : 'CRC32 校验通过，仅在本机预览。';
      vision = state;
      if (state.saved && saved) saved();
    });
  }
  get('takePhoto').onclick = () => shoot(false);
  get('storePhoto').onclick = () => shoot(true);
  get('savePhoto').onclick = async () => {
    if (!preview) return;
    const { name, blob, url } = preview;
    if (window.LoggerPhotos) {
      const image = new FileReader();
      image.onload = () => window.LoggerPhotos.save(name, image.result.split(',')[1]);
      image.readAsDataURL(blob);
    } else {
      const anchor = document.createElement('a');
      anchor.href = url; anchor.download = name; anchor.click();
    }
  };
  function syncAction(role, benchmark = false, streamCrc = false) {
    const threshold = Number(get('syncThreshold').value);
    return async (link, valid) => {
      if (!sync?.delta || !sync.supported) return;
      syncPending = true;
      render();
      try {
        timing = null;
        const s = await link.sync(role, threshold, role === 2 ? Number(get('syncCap').value) : 0, benchmark, false, streamCrc);
        if (valid()) {
          sync = s;
          syncStale = false;
          log(role ? '已启动 LoRa 发现和 FLRC 自适应传输 · ' + (role === 1 ? 'A 发送端' : 'B 接收端') : '已请求停止同步');
        }
      } finally {
        if (valid()) syncPending = false;
      }
    };
  }
  get('syncThreshold').oninput = render;
  get('syncCap').onchange = () => {
    if (!sync?.active || sync.role !== 2 || !sync.delta) return;
    const cap = Number(get('syncCap').value);
    act(async (link, valid) => {
      const s = await link.setSyncCap(cap);
      if (valid()) {
        sync = s;
        log('FLRC 速率上限已更新为' + (cap ? ' ' + rateNames[cap] : '自动'));
      }
    });
  };
  get('syncA').onclick = () => confirmAction('允许远距离读取一次 SD 卡？',
    '请确认 LR2021 已接好 2.4 GHz 天线。LoRa 可在较远距离发现设备。同组接收端可用 FLRC 读取整卡业务文件，包括照片。请只在可信环境使用。同一组固件共享加密密钥，不区分组内接收机。', syncAction(1));
  function confirmReceive(benchmark) {
    const fast = !!sync?.canStreamCrc && get('syncVerify').value === 'stream';
    const policy = fast ?
      '快速模式核对整文件 CRC32、写卡结果和长度，跳过写后全量回读。若需检测 SD 卡静默写入错误，请选择严格模式。' :
      '严格模式核对整文件 CRC32，并在写卡后回读校验。';
    const note = benchmark ?
      '请先在 A 开启发送。B 使用独立测速目录，完成后清理临时文件，保留正常镜像。' :
      '请确认两端已接好 ANT3 2.4 GHz 天线，只有目标发送端开启共享。B 会复用已校验的内容和断点，更新 A_MIRROR 内的同名文件，保留源端已删除的文件。';
    confirmAction(benchmark ? '在 B 端全量测速？' : '通过 FLRC 接收文件？',
      note + policy, syncAction(2, benchmark, fast));
  }
  get('syncB').onclick = () => confirmReceive(false);
  get('syncBench').onclick = () => confirmReceive(true);
  get('syncStop').onclick = () => act(syncAction(0));
  function sdAction(size) {
    return async (link, valid) => {
      const next = await link.sdBench(size);
      if (valid()) {
        sd = next;
        if (sync) sync.sdActive = next.active;
        log(size ? '已启动本机 SD 卡读写测速' : '已请求停止 SD 测速');
      }
    };
  }
  get('sdStart').onclick = () => {
    const size = Number(get('sdSize').value);
    confirmAction('测试本机 SD 卡？', '将新建 ' + size + ' MiB 临时文件，写入、读回并核对内容后清理。测速期间暂停采样写卡，错过的记录不会补写。请保持供电。', sdAction(size));
  };
  get('sdStop').onclick = () => act(sdAction(0));

  return function bind(next, demo = false) {
    generation++;
    clearInterval(timer);
    confirmed = null;
    if (dialog.open) dialog.close();
    resetImage();
    task = polling = unsupported = syncPending = syncStale = false;
    sd = timing = vision = sync = null;
    get('sdSize').value = '1';
    lastSync = 0;
    session = next;
    simulation = demo;
    get('syncThreshold').value = '-105';
    get('syncCap').value = '0';
    get('syncVerify').value = 'stream';
    if (next) {
      const id = generation;
      poll(id);
      timer = setInterval(() => poll(id), document.body.classList.contains('mobile-app') ? 420 : 280);
    }
    render();
  };
}
