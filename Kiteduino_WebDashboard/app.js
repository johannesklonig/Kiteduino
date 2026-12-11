/* Kiteduino board dashboard
 * Talks to the "Kiteduino_Dashboard" firmware over Web Serial (Chrome / Edge).
 * Protocol: text commands out, one JSON object per line back. See Serial_Dashboard.ino.
 */
'use strict';

const $ = (s, el = document) => el.querySelector(s);
const $$ = (s, el = document) => [...el.querySelectorAll(s)];
const esc = (s) => String(s).replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
const NUM_LEDS = 15;
const LDR_DARK = 300;
const FIRMWARE_URL = 'firmware/kiteduino-dashboard.merged.bin';
const ESPRESSIF_VID = 0x303a;

// ---------------------------------------------------------------------------
// Board description (from Kiteduinov3.kicad_sch / .kicad_pcb)
// ---------------------------------------------------------------------------
const PARTS = [
  { id: 'leds',    name: 'LEDs · GPIO3',    sub: 'WS2812B ×15 / 5 V',    chip: 'U24 → U10 · GPIO3', kicker: 'WS2812B / 5 V' },
  { id: 'buzzer',  name: 'Buzzer · GPIO4',  sub: 'MOSFET Q1 / 5 V',      chip: 'BUZZER1 · Q1 · GPIO4', kicker: 'MOSFET / 5 V' },
  { id: 'oled',    name: 'OLED display',    sub: 'SSD1306 · I²C 0x3C',   chip: 'SDA 6 · SCL 7', kicker: 'I²C / 3.3 V' },
  { id: 'rtc',     name: 'Real-time clock', sub: 'RX8130CE · I²C 0x32',  chip: 'U1 · IRQ GPIO10', kicker: 'I²C / CR1220 backup' },
  { id: 'buttons', name: 'Push buttons',    sub: 'GPIO1 · GPIO5 / live', chip: 'SW2 · SW1', kicker: 'Live input / active LOW' },
  { id: 'encoder', name: 'Rotary encoder',  sub: 'GPIO20 · 21 / live',   chip: 'SW4 · A20 B21', kicker: 'Live input / quadrature' },
  { id: 'ldr',     name: 'Light sensor',    sub: 'LDR · GPIO0 / ADC',    chip: 'GPIO0 · ADC1_CH0', kicker: 'Sensor / 3.3 V' },
  { id: 'alarm',   name: 'Wake-up alarm',   sub: 'Sunrise / function',   chip: 'RTC alarm → GPIO10', kicker: 'Function / firmware' },
  { id: 'esp',     name: 'ESP32-C3',        sub: 'Super Mini / USB-C',   chip: 'U2 · USB CDC', kicker: 'MCU / RISC-V 160 MHz' },
];
const partById = Object.fromEntries(PARTS.map((p) => [p.id, p]));

// Hotspots in % of assets/board.png (1272 × 1942)
const HOTSPOTS = [
  { part: 'leds',    l: 5.5,  t: 43,   w: 37,   h: 54.5, tip: 'LEDs / U10–U24' },
  { part: 'rtc',     l: 10,   t: 3,    w: 29.5, h: 28,   tip: 'RTC backup / CR1220' },
  { part: 'rtc',     l: 58.3, t: 6.8,  w: 8.8,  h: 5.8,  tip: 'RTC / RX8130CE' },
  { part: 'buzzer',  l: 79,   t: 2.8,  w: 18.2, h: 16,   tip: 'Buzzer / GPIO4' },
  { part: 'ldr',     l: 84,   t: 19.3, w: 12.2, h: 4.6,  tip: 'Light sensor / GPIO0' },
  { part: 'esp',     l: 48.3, t: 24.4, w: 46.8, h: 23,   tip: 'ESP32-C3 Super Mini' },
  { part: 'oled',    l: 46.8, t: 50.5, w: 50.5, h: 33,   tip: 'OLED / I²C 0x3C' },
  { part: 'buttons', l: 46.8, t: 85.5, w: 11,   h: 11,   tip: 'Button 2 · back / GPIO5' },
  { part: 'encoder', l: 63,   t: 85,   w: 18.5, h: 12,   tip: 'Encoder / GPIO20·21' },
  { part: 'buttons', l: 86.5, t: 85.5, w: 11,   h: 11,   tip: 'Button 1 · select / GPIO1' },
];

// ---------------------------------------------------------------------------
// App state
// ---------------------------------------------------------------------------
const app = {
  link: null,            // SerialLink | DemoLink
  hello: null,           // last hello message
  st: null,              // last state message
  stAt: 0,               // Date.now() when st arrived
  selected: 'leds',
  checklist: JSON.parse(localStorage.getItem('kiteduino.checklist') || '{}'),
  led: { px: Array.from({ length: NUM_LEDS }, () => [0, 0, 0]), fx: 'off', fxStart: performance.now(), localAt: 0, bright: 40, color: '#ff7a1a' },
  ldrHist: [], ldrMin: Infinity, ldrMax: -Infinity,
  oledMsg: '',
  flashB: [0, 0],        // event flash timestamps for buttons
  encDir: 0,
  beepUntil: 0,
  pingTimer: null,
  i2c: null,
};

// ---------------------------------------------------------------------------
// Logging + toast
// ---------------------------------------------------------------------------
const logEl = $('#log');
function log(text, cls = '') {
  const line = document.createElement('div');
  if (cls) line.className = cls;
  line.textContent = `${new Date().toLocaleTimeString()}  ${text}`;
  logEl.appendChild(line);
  while (logEl.childElementCount > 400) logEl.firstChild.remove();
  logEl.scrollTop = logEl.scrollHeight;
}
function toast(text, kind = '') {
  const t = $('#toast');
  t.textContent = text;
  t.className = 'toast' + (kind ? ' ' + kind : '');
}

// ---------------------------------------------------------------------------
// Links
// ---------------------------------------------------------------------------
class SerialLink {
  constructor(onLine, onClose) { this.onLine = onLine; this.onClose = onClose; this.kind = 'usb'; }

  async open(port) {
    this.port = port || await navigator.serial.requestPort({
      filters: [{ usbVendorId: ESPRESSIF_VID }, { usbVendorId: 0x10c4 }, { usbVendorId: 0x1a86 }],
    });
    await this.port.open({ baudRate: 115200 });
    this.encoder = new TextEncoder();
    this.writer = this.port.writable.getWriter();
    this.readLoop();
  }

  async readLoop() {
    const decoder = new TextDecoderStream();
    this.pipeDone = this.port.readable.pipeTo(decoder.writable).catch(() => {});
    this.reader = decoder.readable.getReader();
    let buf = '';
    try {
      for (;;) {
        const { value, done } = await this.reader.read();
        if (done) break;
        buf += value;
        let i;
        while ((i = buf.indexOf('\n')) >= 0) {
          const line = buf.slice(0, i).replace(/\r$/, '');
          buf = buf.slice(i + 1);
          if (line) this.onLine(line);
        }
        if (buf.length > 4096) buf = '';
      }
    } catch (e) {
      if (!this.closing) log('read error: ' + e.message, 'err');
    }
    if (!this.closing) { await this.close(); this.onClose(); }
  }

  async send(line) { await this.writer.write(this.encoder.encode(line + '\n')); }

  async close() {
    this.closing = true;
    try { await this.reader?.cancel(); } catch {}
    try { await this.pipeDone; } catch {}
    try { this.writer?.releaseLock(); } catch {}
    try { await this.port?.close(); } catch {}
  }
}

// A fake board so the UI can be explored (and presented) without hardware
class DemoLink {
  constructor(onLine) {
    this.onLine = onLine; this.kind = 'demo';
    this.s = {
      t0: Date.now(), offset: 37000,          // the demo board runs 37 s ahead
 alarm: { en: true, h: 6, m: 45, phase: 'idle' }, screen: 'clock', overlayUntil: 0,
      cnt: [0, 0], enc: 0, buz: { on: false, dc: false, f: 2700 }, buzUntil: 0,
      led: { fx: 'off', b: 0, c: [0, 0, 0] }, phaseAt: 0,
    };
  }
  async open() {
    this.timer = setInterval(() => this.tick(), 200);
  }
  emit(o) { setTimeout(() => this.onLine(JSON.stringify(o)), 15); }
  ack(cmd, ok, msg) { this.emit({ t: 'ack', cmd, ok, msg }); }
  tick() {
    const s = this.s, now = Date.now();
    if (s.buzUntil && now > s.buzUntil) { s.buz.on = false; s.buzUntil = 0; }
    if (s.overlayUntil && now > s.overlayUntil) s.overlayUntil = 0;
    if (s.alarm.phase === 'sunrise' && now - s.phaseAt > 10000) { s.alarm.phase = 'ringing'; }
    if (s.alarm.phase === 'ringing') s.buz.on = (now % 1400) < 700 && Math.floor((now % 1400) / 120) % 2 === 0;
    const d = new Date(now + s.offset);
    const pad = (v, n = 2) => String(v).padStart(n, '0');
    const raw = Math.round(1700 + 1300 * Math.sin(now / 9000) + 60 * Math.sin(now / 700) + Math.random() * 40);
    this.emit({
      t: 'state', up: Math.floor((now - s.t0) / 1000), rtc: true,
      time: `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())}T${pad(d.getHours())}:${pad(d.getMinutes())}:${pad(d.getSeconds())}`,
      alarm: s.alarm, screen: s.screen, oledDim: raw < LDR_DARK && s.screen === 'clock', overlay: !!s.overlayUntil,
      ldr: { raw, mv: Math.round(raw * 0.8), dark: LDR_DARK },
      btn: [0, 0], cnt: s.cnt, enc: s.enc, buz: s.buz, led: s.led, heap: 251234 - Math.floor(Math.random() * 300),
    });
  }
  async send(line) {
    const s = this.s, [cmd, a, ...r] = line.trim().split(/\s+/);
    switch (cmd) {
      case 'hello':
        this.emit({ t: 'hello', fw: 'kiteduino-dashboard', ver: '1.0.0 (demo)', board: 'Kiteduino v3', mcu: 'ESP32-C3', leds: 15,
          pins: { sda: 6, scl: 7, rtcInt: 10, leds: 3, buzzer: 4, btn1: 1, btn2: 5, encA: 20, encB: 21, ldr: 0 }, build: 'demo' });
        return;
      case 'ping': case 'state': return;
      case 'stop': s.led = { fx: 'off', b: 0, c: [0, 0, 0] }; s.buz.on = false; s.alarm.phase = 'idle'; return this.ack('stop', true, 'all outputs off');
      case 'led':
        if (s.alarm.phase !== 'idle') return this.ack('led', false, 'alarm is running - stop it first');
        if (a === 'fill') { s.led = { fx: 'solid', b: +r[3], c: r.slice(0, 3).map(Number) }; return this.ack('led', true, 'colour set'); }
        if (a === 'px') { s.led.fx = 'solid'; s.led.b = s.led.b || +r[4]; return this.ack('led', true, 'pixel set'); }
        if (a === 'fx') { s.led.fx = r[0]; if (r[1]) s.led.b = +r[1]; return this.ack('led', true, r[0]); }
        if (a === 'off') { s.led = { fx: 'off', b: 0, c: [0, 0, 0] }; return this.ack('led', true, 'strip off'); }
        break;
      case 'buz':
        if (a === 'beep') { s.buz.on = true; s.buzUntil = Date.now() + Math.min(+r[0] || 300, 5000); return this.ack('buz', true, 'beep'); }
        if (a === 'off') { s.buz.on = false; return this.ack('buz', true, 'off'); }
        if (a === 'mode') { s.buz.dc = r[0] === 'dc'; return this.ack('buz', true, s.buz.dc ? 'mode DC (saved)' : 'mode tone (saved)'); }
        if (a === 'freq') { s.buz.f = Math.max(200, Math.min(8000, +r[0])); return this.ack('buz', true, 'frequency saved'); }
        break;
      case 'time': {
        const [Y, M, D, h, m, sec] = [a, ...r].map(Number);
        s.offset = new Date(Y, M - 1, D, h, m, sec).getTime() - Date.now();
        return this.ack('time', true, 'RTC set');
      }
      case 'alarm':
        if (a === 'on' || a === 'off') { s.alarm.en = a === 'on'; return this.ack('alarm', true, 'alarm ' + a); }
        if (a === 'test') { s.alarm.phase = 'sunrise'; s.phaseAt = Date.now(); s.led.fx = 'sunrise'; return this.ack('alarm', true, 'sunrise started'); }
        if (a === 'stop') { s.alarm.phase = 'idle'; s.buz.on = false; s.led = { fx: 'off', b: 0, c: [0, 0, 0] }; return this.ack('alarm', true, 'alarm stopped'); }
        s.alarm.h = +a; s.alarm.m = +r[0]; return this.ack('alarm', true, 'wake-up time saved');
      case 'oled':
        if (a === 'msg') { s.overlayUntil = Date.now() + 6000; return this.ack('oled', true, 'message shown'); }
        if (a === 'clear') { s.overlayUntil = 0; return this.ack('oled', true, 'cleared'); }
        break;
      case 'input': {
        if (s.alarm.phase !== 'idle') { s.alarm.phase = 'idle'; s.buz.on = false; s.led.fx = 'off'; }
        s.overlayUntil = 0;
        if (a === 'b1') { s.cnt[0]++; s.screen = s.screen === 'clock' ? 'menu' : s.screen; this.emit({ t: 'evt', src: 'b1', v: 1, n: s.cnt[0] }); }
        if (a === 'b2') { s.cnt[1]++; s.screen = 'clock'; this.emit({ t: 'evt', src: 'b2', v: 1, n: s.cnt[1] }); }
        if (a === 'cw' || a === 'ccw') { const d = a === 'cw' ? 1 : -1; s.enc += d; if (s.screen === 'clock') s.screen = 'menu'; this.emit({ t: 'evt', src: 'enc', v: d, pos: s.enc }); }
        return this.ack('input', true, a);
      }
      case 'i2c': return this.emit({ t: 'i2c', addr: [50, 60] });
    }
    this.ack(cmd, false, 'unknown command');
  }
  async close() { clearInterval(this.timer); }
}

// ---------------------------------------------------------------------------
// Connect / disconnect
// ---------------------------------------------------------------------------
async function connect(kind, port) {
  if (app.link) await disconnect(true);
  const link = kind === 'demo' ? new DemoLink(onLine) : new SerialLink(onLine, () => onLinkLost());
  try {
    $('#btnConnect').textContent = 'Connecting…';
    await link.open(port);
  } catch (e) {
    $('#btnConnect').textContent = 'Connect';
    if (e.name !== 'NotFoundError') toast('Could not open the port: ' + e.message, 'err');
    return false;
  }
  app.link = link;
  app.hello = null;
  log(kind === 'demo' ? 'demo board started' : 'serial port opened (115200 baud)');
  sendRaw('hello');
  app.pingTimer = setInterval(() => sendRaw(app.hello ? 'ping' : 'hello', true), 1500);
  toast(kind === 'demo' ? 'Demo mode: a simulated Kiteduino. Everything clicks, nothing is real.' : 'Port open, waiting for the board to say hello…');
  renderLink();
  return true;
}

async function disconnect(silent) {
  clearInterval(app.pingTimer);
  const link = app.link;
  app.link = null; app.hello = null; app.st = null;
  if (link) await link.close();
  renderLink();
  if (!silent) toast('Disconnected.');
}

function onLinkLost() {
  clearInterval(app.pingTimer);
  app.link = null; app.hello = null; app.st = null;
  renderLink();
  toast('Board disconnected (USB unplugged or reset).', 'err');
  log('port closed', 'err');
}

function renderLink() {
  const pill = $('#linkPill'), on = !!app.link, demo = app.link?.kind === 'demo';
  pill.className = 'pill mono' + (on ? (demo ? ' demo' : ' on') : '');
  pill.querySelector('span').textContent = !on ? 'BOARD OFFLINE' : demo ? 'DEMO BOARD' : app.hello ? 'BOARD CONNECTED' : 'WAITING FOR BOARD';
  $('#btnConnect').textContent = on && !demo ? 'Disconnect' : 'Connect';
  $('#btnDemo').textContent = demo ? 'Stop demo' : 'Demo mode';
  $('#btnDemo').classList.toggle('on', demo);
  $('#liveDot').className = 'dot' + (on ? (demo ? ' demo' : ' on') : '');
  $('#liveText').textContent = !on ? 'Not connected' : demo ? 'Demo board' : 'Live over USB';
  if (!on) $('#uptime').textContent = 'UP –';
  const h = app.hello;
  $('#connInfo').textContent = !on ? 'No board connected.' :
    h ? `${h.board} · ${h.mcu} · firmware ${h.fw} ${h.ver} · built ${h.build} · ${app.link.kind === 'demo' ? 'simulated' : 'Web Serial 115200 baud'}` :
    'Port open. No hello yet. Is the Kiteduino_Dashboard firmware flashed?';
  updatePanel();
}

// ---------------------------------------------------------------------------
// Sending
// ---------------------------------------------------------------------------
async function sendRaw(line, quiet) {
  if (!app.link) return false;
  try {
    await app.link.send(line);
    if (!quiet) log('→ ' + line, 'tx');
    return true;
  } catch (e) {
    log('write failed: ' + e.message, 'err');
    return false;
  }
}
function cmd(line) {
  if (!app.link) { toast('Connect the board first, or try Demo mode.', 'err'); return false; }
  if (line.startsWith('led') || line === 'stop') app.led.localAt = performance.now();
  sendRaw(line);
  return true;
}

// ---------------------------------------------------------------------------
// Receiving
// ---------------------------------------------------------------------------
function onLine(line) {
  let m;
  if (line[0] !== '{') { log('· ' + line); return; }      // boot messages etc.
  try { m = JSON.parse(line); } catch { log('· ' + line); return; }
  switch (m.t) {
    case 'hello':
      app.hello = m;
      log(`← hello: ${m.board} · ${m.fw} ${m.ver}`);
      if (app.link?.kind !== 'demo') toast(`Connected to ${m.board} (firmware ${m.ver}). Pick a part on the board.`, 'ok');
      renderLink();
      break;
    case 'state':
      if (!app.hello && app.link) { sendRaw('hello', true); }
      app.st = m; app.stAt = Date.now();
      onState(m);
      break;
    case 'evt':
      log(`← ${m.src} ${m.v > 0 ? '+' : ''}${m.v}`);
      if (m.src === 'b1') app.flashB[0] = performance.now();
      if (m.src === 'b2') app.flashB[1] = performance.now();
      if (m.src === 'enc') app.encDir = m.v;
      updatePanel();
      break;
    case 'ack':
      log(`← ${m.cmd}: ${m.ok ? 'ok' : 'ERROR'} – ${m.msg}`, m.ok ? '' : 'err');
      toast(`${m.cmd}: ${m.msg}`, m.ok ? 'ok' : 'err');
      { const a = $('#ack'); if (a) a.textContent = (m.ok ? 'Acknowledged: ' : 'Refused: ') + m.msg; }
      break;
    case 'i2c':
      app.i2c = m.addr;
      log('← i2c: ' + (m.addr.length ? m.addr.map((a) => '0x' + a.toString(16).padStart(2, '0')).join(' ') : 'nothing found'));
      updatePanel();
      break;
    default:
      log('← ' + line);
  }
}

function onState(s) {
  $('#uptime').textContent = `UP ${s.up}s`;
  // LDR history (last 60 s)
  app.ldrHist.push(s.ldr.raw);
  if (app.ldrHist.length > 300) app.ldrHist.shift();
  app.ldrMin = Math.min(app.ldrMin, s.ldr.raw);
  app.ldrMax = Math.max(app.ldrMax, s.ldr.raw);
  // what the LEDs do: a running alarm wins, then the board's report
  // (ignored for a moment after a local command, until the board has caught up)
  if (s.alarm.phase !== 'idle') {
    if (app.led.fx !== 'sunrise-alarm') { app.led.fx = 'sunrise-alarm'; app.led.fxStart = performance.now(); }
  } else if (s.led.fx !== app.led.fx && performance.now() - app.led.localAt > 600) {
    app.led.fx = s.led.fx;
    app.led.fxStart = performance.now();
    if (s.led.fx === 'off') app.led.px.forEach((p) => p.fill(0));
  }
  updatePanel();
}

// ---------------------------------------------------------------------------
// Board + grid + checklist
// ---------------------------------------------------------------------------
function buildBoard() {
  const board = $('#board');
  for (const h of HOTSPOTS) {
    const el = document.createElement('div');
    el.className = 'hotspot';
    el.dataset.part = h.part;
    el.style.cssText = `left:${h.l}%;top:${h.t}%;width:${h.w}%;height:${h.h}%`;
    el.innerHTML = `<span class="tip">${esc(h.tip)}</span>`;
    el.addEventListener('click', () => select(h.part));
    board.appendChild(el);
  }
  $('#portGrid').innerHTML = PARTS.map((p) =>
    `<button class="port" data-part="${p.id}"><b>${esc(p.name)}</b><span>${esc(p.sub)}</span></button>`).join('');
  $$('#portGrid .port').forEach((b) => b.addEventListener('click', () => select(b.dataset.part)));
  renderChecklist();
}

function renderChecklist() {
  const done = PARTS.filter((p) => app.checklist[p.id]).length;
  $('#checkCount').textContent = `${done}/${PARTS.length}`;
  $('#checklist').innerHTML = PARTS.map((p) =>
    `<button class="check-item ${app.checklist[p.id] ? 'done' : ''}" data-part="${p.id}"><span class="c">${app.checklist[p.id] ? '✓' : ''}</span>${esc(p.name)}</button>`).join('');
  $$('#checklist .check-item').forEach((b) => b.addEventListener('click', () => select(b.dataset.part)));
  $$('#portGrid .port').forEach((b) => b.classList.toggle('done', !!app.checklist[b.dataset.part]));
  const ok = !!app.checklist[app.selected];
  $('#btnWorking').textContent = ok ? '✓ Working' : '✓ Mark as working';
  $('#btnWorking').classList.toggle('done', ok);
  $('#checkState').textContent = ok ? '✓ Confirmed by you' : 'Ready for your visual check';
}

function select(id) {
  app.selected = id;
  $$('.hotspot').forEach((h) => h.classList.toggle('sel', h.dataset.part === id));
  $$('#portGrid .port').forEach((b) => b.classList.toggle('sel', b.dataset.part === id));
  const p = partById[id], panel = PANELS[id];
  $('#tryBody').innerHTML = `
    <div class="try-kicker">${esc(p.kicker)}</div>
    <div class="try-title-row"><h1 class="try-title">${esc(p.name)}</h1><span class="chip">${esc(p.chip)}</span></div>
    <p class="try-desc">${panel.desc}</p>
    ${panel.html()}
    <div class="ack" id="ack"></div>`;
  panel.bind?.($('#tryBody'));
  renderChecklist();
  updatePanel();
}

function updatePanel() {
  PANELS[app.selected]?.update?.(app.st);
}

// ---------------------------------------------------------------------------
// Helpers for panels
// ---------------------------------------------------------------------------
const hexToRgb = (h) => [1, 3, 5].map((i) => parseInt(h.slice(i, i + 2), 16));
function hsv(h, s, v) { // h 0..1, s/v 0..1 -> [r,g,b] 0..255
  const i = Math.floor(h * 6), f = h * 6 - i, p = v * (1 - s), q = v * (1 - f * s), t = v * (1 - (1 - f) * s);
  const [r, g, b] = [[v, t, p], [q, v, p], [p, v, t], [p, q, v], [t, p, v], [v, p, q]][((i % 6) + 6) % 6];
  return [r * 255, g * 255, b * 255];
}
function boardDate(s) {
  const [d, t] = s.time.split('T');
  const [Y, M, D] = d.split('-').map(Number), [h, m, sec] = t.split(':').map(Number);
  return new Date(Y, M - 1, D, h, m, sec);
}
const pad2 = (v) => String(v).padStart(2, '0');

// LED preview = the same maths as the firmware effects
function ledFrame(now) {
  const L = app.led, el = now - L.fxStart, st = app.st;
  const v = (st?.led?.b ?? L.bright) / 100;
  const out = [];
  for (let i = 0; i < NUM_LEDS; i++) {
    let c;
    switch (L.fx) {
      case 'rainbow': c = hsv(((el * 20 + i * 65536 / NUM_LEDS) % 65536) / 65536, 1, v); break;
      case 'chase': {
        const head = Math.floor(el / 80) % NUM_LEDS, k = (head - i + NUM_LEDS) % NUM_LEDS;
        c = k < 4 ? hsv(((el * 8) % 65536) / 65536, 1, v / (1 << k)) : [0, 0, 0];
        break;
      }
      case 'sunrise': case 'sunrise-alarm': {
        const p = L.fx === 'sunrise-alarm'
          ? (st?.alarm?.phase === 'ringing' ? 1 : Math.min(1, el / 10000))
          : Math.min(1, (el % 12000) / 10000);
        const lv = p * p, a = [255, 40, 0], b = [255, 190, 110];
        c = a.map((x, j) => (x + (b[j] - x) * p) * lv);
        break;
      }
      case 'breathe': {
        const s = (Math.sin(el / 600) + 1) / 2, base = hexToRgb(L.color);
        c = base.map((x) => x * v * s);
        break;
      }
      case 'solid': c = L.px[i]; break;
      default: c = [0, 0, 0];
    }
    out.push(c);
  }
  return out;
}
function pxStyle([r, g, b]) {
  const m = Math.max(r, g, b);
  if (m < 2) return 'background:#1f2423';
  const k = 255 / m, lift = 0.35 + 0.65 * (m / 255);      // show dim LEDs a bit brighter on screen
  const c = `rgb(${Math.round(r * k * lift)},${Math.round(g * k * lift)},${Math.round(b * k * lift)})`;
  return `background:${c};box-shadow:0 0 ${6 + m / 14}px ${c}`;
}

// OLED mirror (approximation of what the firmware draws, 2-colour 0.96" OLED)
const SCREEN_TITLES = { menu: 'MENU', set_time: 'Set time / date', set_wake: 'Set wake-up time', dev_menu: 'DEV OPTIONS',
  dev_led: 'LED TEST', dev_buzzer: 'BUZZER TEST', dev_ldr: 'BRIGHTNESS (LDR)' };
const WEEKDAYS = ['Sun', 'Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat'];
function drawOled(cv, s) {
  const S = 3, ctx = cv.getContext('2d');
  ctx.fillStyle = '#000'; ctx.fillRect(0, 0, 128 * S, 64 * S);
  if (!s) return;
  ctx.globalAlpha = s.oledDim ? 0.35 : 1;
  ctx.textBaseline = 'top';
  const text = (str, x, y, size) => {
    ctx.fillStyle = y < 16 ? '#ffd84a' : '#5cc8ff';
    ctx.font = `${size === 1 ? 'bold ' : ''}${8 * size * S * 1.05}px ui-monospace, Menlo, monospace`;
    const cw = 6 * size * S;
    [...str].forEach((ch, i) => ctx.fillText(ch, (x * S) + i * cw, y * S));
  };
  const center = (str, y, size) => text(str, (128 - str.length * 6 * size) / 2, y, size);
  const line = (y) => { ctx.fillStyle = '#ffd84a'; ctx.fillRect(0, y * S, 128 * S, S); };

  if (s.overlay) {
    center('DASHBOARD', 0, 1); line(10);
    const msg = app.oledMsg || '…', size = msg.length <= 20 ? 2 : 1, per = Math.floor(128 / (6 * size));
    for (let i = 0, y = 18; i < msg.length && y < 64; i += per, y += 8 * size) text(msg.slice(i, i + per), 0, y, size);
  } else if (s.screen === 'clock' || s.screen === 'splash') {
    if (s.screen === 'splash') { center('Kiteduino', 14, 2); center('Light Alarm', 40, 1); }
    else if (!s.rtc) center('RTC not found!', 28, 1);
    else {
      const d = boardDate(s);
      if (s.alarm.phase !== 'idle') center(s.alarm.phase === 'sunrise' ? 'Good morning!' : 'WAKE UP!', 0, 1);
      else if (s.alarm.en) { text('♪', 0, 0, 1); text(`${pad2(s.alarm.h)}:${pad2(s.alarm.m)}`, 10, 0, 1); }
      else text('Alarm off', 0, 0, 1);
      center(`${pad2(d.getHours())}:${pad2(d.getMinutes())}:${pad2(d.getSeconds())}`, 22, 2);
      center(`${WEEKDAYS[d.getDay()]} ${pad2(d.getDate())}.${pad2(d.getMonth() + 1)}.${d.getFullYear()}`, 50, 1);
    }
  } else {
    center(SCREEN_TITLES[s.screen] || s.screen, 0, 1); line(10);
    center('on-device menu', 30, 1);
    center('use the remote below', 42, 1);
  }
  ctx.globalAlpha = 1;
}

// ---------------------------------------------------------------------------
// Panels
// ---------------------------------------------------------------------------
const PANELS = {
  leds: {
    desc: 'The 15 RGB LEDs make the sunrise. Pick a colour, paint single pixels, or start an effect. The preview mirrors the board.',
    html: () => `
      <div class="stage dark">
        <div class="stage-label">15 pixels · click one to paint it · layout as on the PCB</div>
        <div class="led-grid" id="ledGrid">${Array.from({ length: NUM_LEDS }, (_, i) => `<button class="px" data-i="${i}" title="LED ${i} (U${24 - i})"></button>`).join('')}</div>
      </div>
      <div class="field"><label>Colour &amp; brightness</label>
        <div class="field-row">
          <input type="color" id="ledColor" value="${app.led.color}">
          <div class="swatches">${['#ff7a1a', '#ffbe6e', '#ff2020', '#20ff40', '#2050ff', '#ffffff'].map((c) => `<button class="swatch" data-c="${c}" style="background:${c}" title="${c}"></button>`).join('')}</div>
          <input type="range" id="ledBright" min="0" max="100" value="${app.led.bright}">
          <span class="mono" id="ledBrightVal" style="width:44px">${app.led.bright}%</span>
        </div>
      </div>
      <div class="btn-row"><button class="btn primary" id="ledFill">Fill colour ↗</button></div>
      <div class="btn-row">
        ${['rainbow', 'chase', 'sunrise', 'breathe'].map((f) => `<button class="btn fx" data-fx="${f}">${f[0].toUpperCase() + f.slice(1)}</button>`).join('')}
      </div>
      <div class="btn-row"><button class="btn" id="ledOff">Turn LEDs off</button></div>
      <p class="note">15 LEDs × 60 mA = 0.9 A at full white. That is all a USB port gives, so keep brightness at 50 % or less on a laptop. Commands are refused while the alarm is running.</p>`,
    bind(root) {
      const color = () => hexToRgb(app.led.color);
      $('#ledColor', root).addEventListener('input', (e) => { app.led.color = e.target.value; });
      $$('.swatch', root).forEach((b) => b.addEventListener('click', () => { app.led.color = b.dataset.c; $('#ledColor').value = b.dataset.c; }));
      $('#ledBright', root).addEventListener('input', (e) => { app.led.bright = +e.target.value; $('#ledBrightVal').textContent = e.target.value + '%'; });
      $('#ledFill', root).addEventListener('click', () => {
        const [r, g, b] = color();
        if (cmd(`led fill ${r} ${g} ${b} ${app.led.bright}`)) {
          app.led.fx = 'solid';
          app.led.px.forEach((p) => p.splice(0, 3, r * app.led.bright / 100, g * app.led.bright / 100, b * app.led.bright / 100));
        }
      });
      $$('.px', root).forEach((el) => el.addEventListener('click', () => {
        const i = +el.dataset.i, [r, g, b] = color();
        if (app.led.fx !== 'solid') app.led.px.forEach((p) => p.fill(0));
        if (cmd(`led px ${i} ${r} ${g} ${b} ${app.led.bright}`)) {
          app.led.fx = 'solid';
          app.led.px[i] = [r, g, b].map((x) => x * app.led.bright / 100);
        }
      }));
      $$('.fx', root).forEach((b) => b.addEventListener('click', () => {
        if (b.dataset.fx === 'breathe') {
          const [r, g, bb] = color();      // breathe uses the last filled colour on the board
          cmd(`led fill ${r} ${g} ${bb} 0`);
        }
        if (cmd(`led fx ${b.dataset.fx} ${app.led.bright}`)) { app.led.fx = b.dataset.fx; app.led.fxStart = performance.now(); }
      }));
      $('#ledOff', root).addEventListener('click', () => { if (cmd('led off')) { app.led.fx = 'off'; app.led.px.forEach((p) => p.fill(0)); } });
    },
    update() {
      $$('.fx').forEach((b) => b.classList.toggle('on', app.led.fx === b.dataset.fx));
    },
    frame(now) {
      const f = ledFrame(now);
      $$('#ledGrid .px').forEach((el, i) => { el.style.cssText = pxStyle(f[i]); });
    },
  },

  buzzer: {
    desc: 'A small 5 V buzzer switched by a MOSFET. Make it beep and tune it. The alarm uses the mode and frequency you set here.',
    html: () => `
      <div class="stage"><div class="stage-label">Output state</div>
        <div class="speaker" id="speaker">
          <svg width="150" height="110" viewBox="0 0 150 110" fill="none" stroke="#1d2120" stroke-width="3">
            <rect x="14" y="20" width="70" height="70" rx="6" fill="#4bb08a"/>
            <circle cx="49" cy="55" r="10" fill="#1d2120"/>
            <path class="wave w1" d="M96 40 q10 15 0 30"/><path class="wave w2" d="M108 30 q18 25 0 50"/><path class="wave w3" d="M120 20 q26 35 0 70"/>
          </svg>
          <div><div class="big-num" id="buzState">OFF</div><div class="mono small dim" id="buzInfo"></div></div>
        </div>
      </div>
      <div class="btn-row">
        <button class="btn primary" data-beep="300">Beep ↗</button>
        <button class="btn" data-beep="1000">Long beep · 1 s</button>
        <button class="btn" id="buzPattern">Alarm pattern</button>
        <button class="btn" id="buzOff">Silence</button>
      </div>
      <div class="field"><label>Mode</label>
        <div class="seg"><button class="btn" data-mode="tone">Tone · passive buzzer (PWM)</button><button class="btn" data-mode="dc">DC · active buzzer</button></div>
      </div>
      <div class="field"><label>Frequency (Tone mode) · <span id="freqVal">2700</span> Hz</label>
        <input type="range" id="buzFreq" min="200" max="8000" step="100" value="2700">
      </div>
      <p class="note">Beeps stop by themselves after at most 5 s. Mode and frequency are saved on the board, so the alarm will sound the same.</p>`,
    bind(root) {
      $$('[data-beep]', root).forEach((b) => b.addEventListener('click', () => {
        if (cmd(`buz beep ${b.dataset.beep}`)) app.beepUntil = performance.now() + +b.dataset.beep;
      }));
      $('#buzPattern', root).addEventListener('click', () => {
        [0, 240, 480].forEach((t) => setTimeout(() => cmd('buz beep 120'), t));
        app.beepUntil = performance.now() + 600;
      });
      $('#buzOff', root).addEventListener('click', () => { cmd('buz off'); app.beepUntil = 0; });
      $$('[data-mode]', root).forEach((b) => b.addEventListener('click', () => cmd(`buz mode ${b.dataset.mode}`)));
      const f = $('#buzFreq', root);
      f.addEventListener('input', () => { $('#freqVal').textContent = f.value; f.dataset.dirty = '1'; });
      f.addEventListener('change', () => { cmd(`buz freq ${f.value}`); setTimeout(() => delete f.dataset.dirty, 600); });
    },
    update(s) {
      const on = (s?.buz?.on) || performance.now() < app.beepUntil;
      $('#speaker')?.classList.toggle('on', !!on);
      const st = $('#buzState'); if (st) st.textContent = on ? 'BEEP' : 'OFF';
      if (!s) return;
      $('#buzInfo').textContent = s.buz.dc ? 'DC mode · MOSFET on/off' : `Tone mode · ${s.buz.f} Hz PWM`;
      $$('[data-mode]').forEach((b) => b.classList.toggle('on', (b.dataset.mode === 'dc') === s.buz.dc));
      const f = $('#buzFreq');
      if (f && !f.dataset.dirty && document.activeElement !== f) { f.value = s.buz.f; $('#freqVal').textContent = s.buz.f; }
      if (f) f.disabled = s.buz.dc;
    },
  },

  oled: {
    desc: 'The 0.96" OLED (yellow top rows, blue below). The mirror shows what the board is showing. Send it a message, or use the remote to work the real menu.',
    html: () => `
      <div class="stage dark"><div class="stage-label">Live mirror · approximate</div>
        <div class="oled-frame"><canvas id="oled" class="oled" width="384" height="192"></canvas></div>
      </div>
      <div class="remote">
        <button class="btn" data-in="ccw">⟲ Turn left</button>
        <button class="btn primary" data-in="b1">Button 1 · OK</button>
        <button class="btn" data-in="b2">Button 2 · Back</button>
        <button class="btn" data-in="cw">Turn right ⟳</button>
      </div>
      <div class="field"><label>Message for the display</label>
        <div class="field-row">
          <input type="text" id="oledText" maxlength="80" placeholder="Hello Tech &amp; Treats!" style="flex:1">
          <button class="btn primary" id="oledSend">Show on OLED ↗</button>
          <button class="btn" id="oledClear">Clear</button>
        </div>
      </div>
      <p class="note">A message stays for 6 seconds or until someone touches a button or the encoder. Umlauts are converted (ä → ae). The remote acts exactly like the real buttons.</p>`,
    bind(root) {
      $$('[data-in]', root).forEach((b) => b.addEventListener('click', () => cmd(`input ${b.dataset.in}`)));
      const send = () => {
        const raw = $('#oledText').value.trim();
        if (!raw) return;
        const msg = raw.replace(/ä/g, 'ae').replace(/ö/g, 'oe').replace(/ü/g, 'ue').replace(/Ä/g, 'Ae').replace(/Ö/g, 'Oe').replace(/Ü/g, 'Ue').replace(/ß/g, 'ss')
          .replace(/[^\x20-\x7e]/g, '?').slice(0, 80);
        if (cmd(`oled msg ${msg}`)) app.oledMsg = msg;
      };
      $('#oledSend', root).addEventListener('click', send);
      $('#oledText', root).addEventListener('keydown', (e) => { if (e.key === 'Enter') send(); });
      $('#oledClear', root).addEventListener('click', () => cmd('oled clear'));
    },
    update(s) { const cv = $('#oled'); if (cv) drawOled(cv, s); },
  },

  rtc: {
    desc: 'The Epson RX8130CE keeps the time, and a CR1220 coin cell keeps it running while USB is unplugged. Compare it with your computer and sync with one click.',
    html: () => `
      <div class="stage"><div class="stage-label">Board vs. this computer</div>
        <div class="clocks" style="margin-top:10px">
          <div class="clock-box"><div class="stage-label">Kiteduino RTC</div><div class="big-num" id="rtcBoard">--:--:--</div><div class="mono small dim" id="rtcBoardDate">–</div></div>
          <div class="clock-box"><div class="stage-label">This computer</div><div class="big-num" id="rtcPc">--:--:--</div><div class="mono small dim" id="rtcPcDate">–</div></div>
        </div>
        <div class="drift" id="rtcDrift">Drift: –</div>
      </div>
      <div class="btn-row"><button class="btn primary" id="rtcSync">Sync with this computer ↗</button></div>
      <div class="field"><label>Or set a time by hand</label>
        <div class="field-row"><input type="datetime-local" step="1" id="rtcManual" style="flex:1"><button class="btn" id="rtcSet">Set</button></div>
      </div>
      <p class="note">If the coin cell was empty, the board starts at the moment the firmware was compiled. A few seconds of drift per month is normal.</p>`,
    bind(root) {
      const sendDate = (d) => cmd(`time ${d.getFullYear()} ${d.getMonth() + 1} ${d.getDate()} ${d.getHours()} ${d.getMinutes()} ${d.getSeconds()}`);
      $('#rtcSync', root).addEventListener('click', () => sendDate(new Date(Date.now() + 300)));
      $('#rtcSet', root).addEventListener('click', () => {
        const v = $('#rtcManual').value;
        if (!v) return toast('Pick a date and time first.', 'err');
        sendDate(new Date(v));
      });
    },
    update(s) {
      const now = new Date();
      if (!$('#rtcPc')) return;
      $('#rtcPc').textContent = now.toLocaleTimeString('de-DE');
      $('#rtcPcDate').textContent = now.toLocaleDateString('de-DE', { weekday: 'short', day: '2-digit', month: '2-digit', year: 'numeric' });
      if (!s) return;
      if (!s.rtc) { $('#rtcBoard').textContent = 'n/a'; $('#rtcDrift').textContent = 'RTC not found on I²C 0x32: check U1 and its solder joints.'; $('#rtcDrift').className = 'drift bad'; return; }
      const b = boardDate(s);
      $('#rtcBoard').textContent = b.toLocaleTimeString('de-DE');
      $('#rtcBoardDate').textContent = b.toLocaleDateString('de-DE', { weekday: 'short', day: '2-digit', month: '2-digit', year: 'numeric' });
      const drift = Math.round((b.getTime() - app.stAt) / 1000);
      $('#rtcDrift').textContent = drift === 0 ? 'Drift: 0 s, in sync ✓' : `Drift: ${drift > 0 ? '+' : ''}${drift} s ${Math.abs(drift) > 2 ? '· press Sync' : ''}`;
      $('#rtcDrift').className = 'drift' + (Math.abs(drift) > 2 ? ' bad' : '');
    },
  },

  buttons: {
    desc: 'Two tactile switches, read live. Press them on the board and watch them light up here. On the PCB, Button 2 is on the left and Button 1 is on the right.',
    html: () => `
      <div class="stage"><div class="stage-label">Live input · as seen by the ESP32</div>
        <div class="leds-live">
          <div class="lamp" id="lamp1"><div class="ball"></div><b>Button 2 · Back</b><span>SW1 · GPIO5 · <span id="cnt1">0</span> presses</span></div>
          <div class="lamp" id="lamp0"><div class="ball"></div><b>Button 1 · Select</b><span>SW2 · GPIO1 · <span id="cnt0">0</span> presses</span></div>
        </div>
      </div>
      <div class="btn-row"><button class="btn" data-in="b2">Simulate Button 2</button><button class="btn" data-in="b1">Simulate Button 1</button></div>
      <p class="note">Active LOW with external 2.2 kΩ pull-ups. Every press is sent as an event, so short taps are never missed even though the pin state only updates every 200 ms.</p>`,
    bind(root) { $$('[data-in]', root).forEach((b) => b.addEventListener('click', () => cmd(`input ${b.dataset.in}`))); },
    update(s) {
      const t = performance.now();
      [0, 1].forEach((i) => {
        const el = $('#lamp' + i); if (!el) return;
        el.classList.toggle('on', !!(s?.btn?.[i]) || t - app.flashB[i] < 250);
        if (s) $('#cnt' + i).textContent = s.cnt[i];
      });
    },
  },

  encoder: {
    desc: 'The rotary encoder drives the menu. Turn it and the dial follows. 4 quadrature steps make one click.',
    html: () => `
      <div class="stage"><div class="stage-label">Position (clicks since boot)</div>
        <div class="knob-wrap">
          <svg class="knob" id="knob" viewBox="0 0 120 120">
            <circle cx="60" cy="60" r="54" fill="#cfd5d3" stroke="#1d2120" stroke-width="3"/>
            ${Array.from({ length: 20 }, (_, i) => `<line x1="60" y1="8" x2="60" y2="14" stroke="#8a9290" stroke-width="2" transform="rotate(${i * 18} 60 60)"/>`).join('')}
            <circle cx="60" cy="60" r="34" fill="#2a2f2e"/>
            <rect x="57" y="28" width="6" height="22" rx="3" fill="#c6f135"/>
          </svg>
          <div><div class="big-num" id="encPos">0</div><div class="mono small dim" id="encDir">–</div></div>
        </div>
      </div>
      <div class="btn-row"><button class="btn" data-in="ccw">⟲ Simulate left</button><button class="btn" data-in="cw">Simulate right ⟳</button></div>
      <p class="note">Wrong direction? Set <span class="mono">ENC_REVERSE true</span> in the firmware. Skipping clicks? Check <span class="mono">ENC_STEPS_PER_DETENT</span>.</p>`,
    bind(root) { $$('[data-in]', root).forEach((b) => b.addEventListener('click', () => cmd(`input ${b.dataset.in}`))); },
    update(s) {
      if (!s || !$('#knob')) return;
      $('#knob').style.transform = `rotate(${s.enc * 18}deg)`;
      $('#encPos').textContent = s.enc;
      $('#encDir').textContent = app.encDir > 0 ? 'last turn: right ⟳' : app.encDir < 0 ? 'last turn: left ⟲' : 'not turned yet';
    },
  },

  ldr: {
    desc: 'A light-dependent resistor in a voltage divider on GPIO0. More light gives a higher reading. In the dark the clock dims the OLED.',
    html: () => `
      <div class="stage"><div class="stage-label">ADC reading · 0–4095</div>
        <div class="field-row" style="justify-content:space-between;margin-top:6px">
          <div class="big-num" id="ldrRaw">–</div>
          <div class="mono" style="text-align:right"><div id="ldrMv">– mV</div><div id="ldrState" class="small dim">–</div></div>
        </div>
        <div class="bar"><div id="ldrBar" style="width:0"></div><span class="mark" style="left:${(LDR_DARK / 4095) * 100}%" title="dark threshold ${LDR_DARK}"></span></div>
        <canvas class="spark" id="ldrSpark" width="600" height="70"></canvas>
        <div class="mono small dim" id="ldrMinMax">min – · max –</div>
      </div>
      <div class="btn-row"><button class="btn" id="ldrReset">Reset min / max</button></div>
      <p class="note">Cover the sensor with a finger, then shine a phone torch on it. The red mark is the dark threshold (${LDR_DARK}). The graph shows the last 60 s.</p>`,
    bind(root) {
      $('#ldrReset', root).addEventListener('click', () => { app.ldrMin = Infinity; app.ldrMax = -Infinity; app.ldrHist = []; updatePanel(); });
    },
    update(s) {
      if (!s || !$('#ldrRaw')) return;
      $('#ldrRaw').textContent = s.ldr.raw;
      $('#ldrMv').textContent = s.ldr.mv + ' mV';
      $('#ldrState').textContent = s.ldr.raw < LDR_DARK ? 'dark · OLED dims' : 'bright';
      $('#ldrBar').style.width = (s.ldr.raw / 4095) * 100 + '%';
      $('#ldrMinMax').textContent = isFinite(app.ldrMin) ? `min ${app.ldrMin} · max ${app.ldrMax}` : 'min – · max –';
      const cv = $('#ldrSpark'), ctx = cv.getContext('2d'), H = cv.height, W = cv.width;
      ctx.clearRect(0, 0, W, H);
      ctx.strokeStyle = '#c2413a55'; ctx.beginPath(); ctx.moveTo(0, H - (LDR_DARK / 4095) * H); ctx.lineTo(W, H - (LDR_DARK / 4095) * H); ctx.stroke();
      ctx.strokeStyle = '#1d2120'; ctx.lineWidth = 2; ctx.beginPath();
      app.ldrHist.forEach((v, i) => { const x = (i / 299) * W, y = H - (v / 4095) * (H - 4) - 2; i ? ctx.lineTo(x, y) : ctx.moveTo(x, y); });
      ctx.stroke();
    },
  },

  alarm: {
    desc: 'The light alarm itself. At the wake-up time the RTC pulls GPIO10 low, the LEDs fade in for 10 s like a sunrise, and then the buzzer beeps until you press any button.',
    html: () => `
      <div class="stage"><div class="stage-label">Alarm state</div>
        <div class="sun" style="margin-top:12px">
          <div class="sun-disc" id="sunDisc"></div>
          <div><div class="big-num" id="alarmTime">--:--</div><div class="mono small" id="alarmPhase">–</div></div>
        </div>
      </div>
      <div class="field"><label>Wake-up time</label>
        <div class="field-row">
          <input type="time" id="alarmInput" value="07:00">
          <button class="btn primary" id="alarmSave">Save wake-up time ↗</button>
          <label class="toggle"><input type="checkbox" id="alarmEn"> Alarm on</label>
        </div>
      </div>
      <div class="btn-row"><button class="btn" id="alarmTest">☀ Test sunrise now</button><button class="btn" id="alarmStop">Stop alarm</button></div>
      <p class="note">Everything is saved in the ESP32's flash (NVS) and in the RTC alarm registers, so the alarm still works with the computer switched off.</p>`,
    bind(root) {
      $('#alarmSave', root).addEventListener('click', () => {
        const [h, m] = $('#alarmInput').value.split(':').map(Number);
        if (isNaN(h)) return;
        cmd(`alarm ${h} ${m}`);
        if (!$('#alarmEn').checked) setTimeout(() => cmd('alarm on'), 150);
      });
      $('#alarmEn', root).addEventListener('change', (e) => cmd(`alarm ${e.target.checked ? 'on' : 'off'}`));
      $('#alarmTest', root).addEventListener('click', () => cmd('alarm test'));
      $('#alarmStop', root).addEventListener('click', () => cmd('alarm stop'));
    },
    update(s) {
      if (!s || !$('#sunDisc')) return;
      const a = s.alarm;
      $('#sunDisc').className = 'sun-disc ' + a.phase;
      $('#alarmTime').textContent = `${pad2(a.h)}:${pad2(a.m)}`;
      $('#alarmPhase').textContent = a.phase === 'sunrise' ? 'SUNRISE · LEDs fading in' : a.phase === 'ringing' ? 'RINGING · press any button' : a.en ? 'ARMED · waiting for the wake-up time' : 'OFF';
      const inp = $('#alarmInput');
      if (document.activeElement !== inp) inp.value = `${pad2(a.h)}:${pad2(a.m)}`;
      $('#alarmEn').checked = a.en;
    },
  },

  esp: {
    desc: 'The brain: an ESP32-C3 Super Mini (RISC-V, Wi-Fi + BLE) with native USB. It runs the alarm and talks to this page over USB serial.',
    html: () => `
      <div class="stage"><div class="stage-label">Board info</div>
        <dl class="kv" id="espKv" style="margin-top:10px"></dl>
      </div>
      <div class="btn-row"><button class="btn primary" id="i2cScan">Scan I²C bus ↗</button><button class="btn" id="espFlash">⤒ Flash firmware…</button></div>
      <div class="mono small" id="i2cResult" style="margin-top:10px"></div>
      <p class="note">Expected on the I²C bus: 0x32 (RTC) and 0x3C (OLED). If one is missing, check its solder joints and the SDA/SCL lines (GPIO6/7).</p>`,
    bind(root) {
      $('#i2cScan', root).addEventListener('click', () => { if (cmd('i2c scan')) { app.i2c = null; $('#i2cResult').textContent = 'scanning…'; } });
      $('#espFlash', root).addEventListener('click', openFlash);
    },
    update(s) {
      const kv = $('#espKv'); if (!kv) return;
      const h = app.hello, p = h?.pins;
      const rows = [
        ['Firmware', h ? `${h.fw} ${h.ver}` : '–'], ['Built', h?.build ?? '–'],
        ['Uptime', s ? `${s.up} s` : '–'], ['Free heap', s ? `${(s.heap / 1024).toFixed(1)} kB` : '–'],
        ['Screen', s?.screen ?? '–'],
        ['Pins', p ? `LED ${p.leds} · BUZ ${p.buzzer} · SDA ${p.sda} · SCL ${p.scl} · RTC-INT ${p.rtcInt}` : '–'],
        ['', p ? `BTN1 ${p.btn1} · BTN2 ${p.btn2} · ENC ${p.encA}/${p.encB} · LDR ${p.ldr}` : ''],
      ];
      kv.innerHTML = rows.map(([k, v]) => `<dt>${esc(k)}</dt><dd>${esc(v)}</dd>`).join('');
      if (app.i2c) {
        const names = { 0x32: 'RX8130CE RTC', 0x3c: 'SSD1306 OLED' };
        const found = app.i2c.map((a) => `0x${a.toString(16).padStart(2, '0')}${names[a] ? ' · ' + names[a] + ' ✓' : ' · unknown'}`);
        const missing = Object.keys(names).map(Number).filter((a) => !app.i2c.includes(a)).map((a) => `0x${a.toString(16)} · ${names[a]} MISSING`);
        $('#i2cResult').innerHTML = [...found, ...missing].map(esc).join('<br>') || 'No devices found. Check SDA/SCL.';
      }
    },
  },
};

// ---------------------------------------------------------------------------
// Firmware flashing (esptool-js, vendored)
// ---------------------------------------------------------------------------
function openFlash() {
  if (!('serial' in navigator)) return toast('Flashing needs Chrome or Edge (Web Serial).', 'err');
  $('#flashBar').style.width = '0';
  $('#flashLog').textContent = '';
  $('#flashDialog').showModal();
}
function flog(t) { const el = $('#flashLog'); el.textContent += t + '\n'; el.scrollTop = el.scrollHeight; }

async function startFlash() {
  const btn = $('#btnStartFlash');
  btn.disabled = true;
  let transport;
  try {
    const src = $('input[name=src]:checked').value;
    let data;
    if (src === 'file') {
      const f = $('#flashFile').files[0];
      if (!f) throw new Error('Choose a .bin file first.');
      data = new Uint8Array(await f.arrayBuffer());
      flog(`File: ${f.name} (${data.length} bytes)`);
    } else {
      const r = await fetch(FIRMWARE_URL, { cache: 'no-store' });
      if (!r.ok) throw new Error(`Bundled firmware not found (${FIRMWARE_URL}). Build it first (see README).`);
      data = new Uint8Array(await r.arrayBuffer());
      flog(`Bundled firmware: ${data.length} bytes`);
    }

    // reuse the open port, otherwise ask for one
    let port = app.link?.kind === 'usb' ? app.link.port : null;
    if (app.link) await disconnect(true);
    if (!port) port = await navigator.serial.requestPort({ filters: [{ usbVendorId: ESPRESSIF_VID }] });

    const { ESPLoader, Transport } = await import('./vendor/esptool-js-0.7.1.bundle.js');
    transport = new Transport(port, false);
    const terminal = { clean() {}, writeLine: (d) => flog(d), write: (d) => flog(d) };
    const loader = new ESPLoader({ transport, baudrate: 921600, terminal });
    flog('Connecting to the bootloader…');
    const chip = await loader.main();
    flog('Chip: ' + chip);
    await loader.writeFlash({
      fileArray: [{ data, address: 0x0 }],
      flashMode: 'keep', flashFreq: 'keep', flashSize: 'keep',
      eraseAll: $('#eraseAll').checked, compress: true,
      reportProgress: (_i, written, total) => { $('#flashBar').style.width = `${(written / total) * 100}%`; },
    });
    flog('Done. Resetting the board…');
    await loader.after('hard_reset');
    await transport.disconnect();
    transport = null;
    toast('Firmware flashed. Reconnecting…', 'ok');
    setTimeout(reconnectAfterFlash, 2500);
  } catch (e) {
    flog('ERROR: ' + (e.message || e));
    toast('Flashing failed: ' + (e.message || e), 'err');
    try { await transport?.disconnect(); } catch {}
  } finally {
    btn.disabled = false;
  }
}

async function reconnectAfterFlash(attempt = 0) {
  // the C3 re-enumerates after reset; permission is kept, so getPorts() finds it again
  const ports = (await navigator.serial.getPorts()).filter((p) => p.getInfo().usbVendorId === ESPRESSIF_VID);
  for (const p of ports) {
    try { if (await connect('usb', p)) { $('#flashDialog').close(); return; } } catch {}
  }
  if (attempt < 6) setTimeout(() => reconnectAfterFlash(attempt + 1), 1000);
  else toast('Flashed. Press Connect to talk to the board.', 'ok');
}

// ---------------------------------------------------------------------------
// Wiring
// ---------------------------------------------------------------------------
function init() {
  buildBoard();
  select('leds');

  if (!('serial' in navigator)) {
    const n = $('#notice');
    n.hidden = false;
    n.innerHTML = '<b>This browser has no Web Serial.</b> Use Chrome or Edge on a desktop computer to talk to the board. Demo mode still works.';
    $('#btnConnect').disabled = true;
    $('#btnFlash').disabled = true;
  } else if (location.protocol === 'file:') {
    const n = $('#notice');
    n.hidden = false;
    n.innerHTML = 'Opened as a file: firmware flashing needs a local web server. Start <span class="mono">start-dashboard.command</span> (Mac) or run <span class="mono">python3 -m http.server</span> in this folder and open <span class="mono">http://localhost:8000</span>.';
  }

  $('#btnConnect').addEventListener('click', () => (app.link && app.link.kind === 'usb') ? disconnect() : connect('usb'));
  $('#btnDemo').addEventListener('click', () => (app.link?.kind === 'demo') ? disconnect() : connect('demo'));
  $('#btnStop').addEventListener('click', () => { cmd('stop'); app.led.fx = 'off'; app.led.px.forEach((p) => p.fill(0)); app.beepUntil = 0; });
  $('#btnWorking').addEventListener('click', () => {
    app.checklist[app.selected] = !app.checklist[app.selected];
    localStorage.setItem('kiteduino.checklist', JSON.stringify(app.checklist));
    renderChecklist();
  });
  $('#btnResetChecklist').addEventListener('click', () => {
    app.checklist = {};
    localStorage.setItem('kiteduino.checklist', '{}');
    renderChecklist();
  });
  $('#btnFlash').addEventListener('click', openFlash);
  $('#btnStartFlash').addEventListener('click', startFlash);
  $('#rawForm').addEventListener('submit', (e) => {
    e.preventDefault();
    const v = $('#rawInput').value.trim();
    if (v && cmd(v)) $('#rawInput').value = '';
  });
  navigator.serial?.addEventListener('disconnect', (e) => {
    if (app.link?.kind === 'usb' && e.target === app.link.port) onLinkLost();
  });

  // is a bundled firmware there?
  if (location.protocol !== 'file:') {
    fetch(FIRMWARE_URL, { method: 'HEAD', cache: 'no-store' }).then((r) => {
      if (!r.ok) throw 0;
      const kb = r.headers.get('content-length');
      if (kb) $('#bundledName').textContent += ` (${Math.round(kb / 1024)} kB)`;
    }).catch(() => {
      $('#bundledName').textContent += ' (not built yet)';
      $('input[name=src][value=file]').checked = true;
    });
  }

  // animation loop for LED preview, live clocks and button flashes
  let lastSlow = 0;
  const tick = (now) => {
    PANELS[app.selected]?.frame?.(now);
    if (now - lastSlow > 100) {
      lastSlow = now;
      if (['rtc', 'buttons', 'buzzer'].includes(app.selected)) updatePanel();
    }
    requestAnimationFrame(tick);
  };
  requestAnimationFrame(tick);
  renderLink();
}

init();
