// The Switch receiver's page: fpvDROID's Android menu in a browser (GPL-2.0-only; credits in index.html).
// The receiver is a native program; this page only shows its pictures and status, and sends it commands (/ws).

const $ = (id) => document.getElementById(id);
const el = (tag, cls, ...kids) => {
  const e = document.createElement(tag);
  if (cls) e.className = cls;
  e.append(...kids);
  return e;
};
const text = (e, s) => { if (e.textContent !== s) e.textContent = s; };
const num = (v) => (typeof v === 'number' && Number.isFinite(v) ? v : null);
const clamp = (v, lo, hi) => Math.min(hi, Math.max(lo, v));

// ---------------------------------------------------------------- settings of the page, kept in this browser
const DEFAULTS = {
  mhz: 0, band: 'U', tab: 0, recent: [], aspect: '4:3', size: 100, osd: true, fcOsd: true, nosignal: 'dim',
  brightness: 100, contrast: 100, saturation: 100, span: 'live', system: 'analog', autoRecord: false, autoStop: false,
};
const s = { ...DEFAULTS };
try { Object.assign(s, JSON.parse(localStorage.getItem('swrx') || '{}')); } catch {}
const keep = (k, v) => {
  s[k] = v;
  try { localStorage.setItem('swrx', JSON.stringify(s)); } catch {}
};

// ---------------------------------------------------------------- channels (Settings.kt)
const BANDS = [['R', 'Raceband'], ['F', 'Fatshark'], ['A', 'Boscam A'], ['B', 'Boscam B'], ['E', 'Boscam E'], ['L', 'Lowband']];
const TABLE = {
  A: [5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725], B: [5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866],
  E: [5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945], F: [5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880],
  R: [5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917], L: [5362, 5399, 5436, 5473, 5510, 5547, 5584, 5621],
};
// what the receiver says it can tune ("ok": true); null until it has said so. Band "U" is all of them together.
let reach = null;
const blocked = (name) => !!(reach && name && !reach.has(name));
const chans = (band) => (band === 'U' ? ALL.filter((c) => reach?.has(c.name)).sort((a, b) => a.mhz - b.mhz)
  : TABLE[band].map((mhz, i) => ({ band, name: band + (i + 1), mhz })));
const ALL = BANDS.flatMap(([b]) => chans(b));
if (!TABLE[s.band]) s.band = 'U';
if (!Array.isArray(s.recent)) s.recent = [];
/** The band to show for a channel: "All" stays. */
const enter = (band) => { if (band && s.band !== 'U') keep('band', band); };
/** The channel a frequency is on (a transmitter is a few MHz out at worst); the picked band wins a tie. */
function channelAt(mhz, maxOff = 4) {
  let best = null, off = maxOff;
  for (const c of [...chans(s.band), ...ALL]) {
    const d = Math.abs(c.mhz - mhz);
    if (d < off - 0.01) { off = d; best = c; }
  }
  return best;
}
const nameOf = (mhz) => (mhz ? channelAt(mhz)?.name ?? `${Math.round(mhz)}` : '');

// ---------------------------------------------------------------- the link
let ws = null, up = false, retry = 0, retryTimer = 0, quitting = false;
let st = {}, stAt = 0;           // the last status, and when
let resumed = false;             // this connection's first idle has been dealt with
let userStopped = false;
let notice = '', noticeUntil = 0, noticeTone = 'warn'; // a refused command or a saved file, said for a few seconds
function tell(words, tone = 'warn') {
  notice = words;
  noticeTone = tone;
  noticeUntil = now() + (tone === 'warn' ? 6000 : 4000);
}
const now = () => performance.now();

function connect() {
  clearTimeout(retryTimer);
  if (ws || quitting) return;
  const sock = ws = new WebSocket(`${location.protocol === 'https:' ? 'wss' : 'ws'}://${location.host}/ws`);
  sock.binaryType = 'arraybuffer';
  sock.onopen = () => { up = true; retry = 0; resumed = false; stAt = now(); log('connected'); render(); };
  sock.onmessage = ({ data }) => (typeof data === 'string' ? onText(data) : onFrame(data));
  sock.onclose = () => {
    if (ws !== sock) return;
    ws = null;
    if (up) log('disconnected');
    up = false;
    st = {};
    pending = null;
    if (quitting) return stopped();
    retryTimer = setTimeout(connect, Math.min(5000, 500 * 2 ** retry++));
    render();
  };
}
function send(cmd) {
  if (!up || ws?.readyState !== 1) return false;
  ws.send(cmd);
  if (cmd !== 'ack') log(`> ${cmd}`);
  return true;
}
function onText(data) {
  let m;
  try { m = JSON.parse(data); } catch { return; }
  if (m?.ev === 'status') onStatus(m);
  else if (m?.ev === 'log') log(String(m.text ?? ''));
  else if (m?.ev === 'reply') {
    log(`< ${m.cmd} ${m.ok ? 'ok' : 'failed'}${m.text ? `: ${m.text}` : ''}`);
    if (m.ok === false) {
      tell(m.text || `The receiver refused "${m.cmd}"`);
      if (String(m.cmd).startsWith('watch')) tuning = null;
      held.clear();
      render();
    }
  }
}

// ---------------------------------------------------------------- commands
let tuning = null; // { mhz, at }: asked for, not yet confirmed by a status
function tune(mhz, band) {
  enter(band);
  keep('mhz', mhz);
  userStopped = false;
  forgetPicture();
  tuning = send(`watch ${mhz}`) ? { mhz, at: now() } : null;
  render();
}
const held = new Map(); // a receiver setting just changed here: shown so until the receiver says it too
function setting(k, dflt) {
  const h = held.get(k), v = st.set?.[k];
  if (h && now() - h.at < 2500 && String(v) !== h.v) return h.v;
  held.delete(k);
  return v == null ? dflt : String(v);
}
function change(k, v) {
  if (send(`set ${k} ${v}`)) held.set(k, { v, at: now() });
  render();
}
/** HDZero instead of analog video: the receiver's setting "system". */
const hdzero = () => setting('system', 'analog') === 'hdzero';
function scan() {
  if (st.mode === 'scan') { userStopped = true; return send('stop'); }
  userStopped = false;
  tuning = null;
  release();
  bandDb.clear();
  send('scan');
}

// ---------------------------------------------------------------- the picture
const stage = $('stage'), canvas = $('video'), preview = $('preview');
const ctx = canvas.getContext('2d', { alpha: false });
let pending = null;              // a frame waiting to be painted
let raw = null;                  // the last picture: { w, h, px }
let paintedAt = 0, paintedClock = '', lastTs = null;
let unlockedAt = 0;              // since when there has been no lock (0: there is, or the receiver does not say)
let everLocked = false;          // on this channel
let adjusted = null;             // the picture after brightness, contrast and saturation
let shownKey = null;             // what the canvas shows in place of live video ('' : live)
let peeking = false, isOpen = true;

function onFrame(buf) {
  if (pending) send('ack');      // (not expected: one frame is in flight at a time)
  else requestAnimationFrame(paintPending);
  pending = buf;
}
function paintPending() {
  const buf = pending;
  pending = null;
  if (!buf) return;
  try {
    if (buf.byteLength < 16) return;
    const d = new DataView(buf), w = d.getUint32(0, true), h = d.getUint32(4, true), ts = d.getFloat64(8, true);
    if (!w || !h || w > 4096 || h > 4096 || buf.byteLength < 16 + w * h * 4) return log(`bad frame ${w}x${h}, ${buf.byteLength} bytes`);
    if (tuning) return;          // still the channel before
    if (ts === lastTs) return;   // the same picture again is not a new one
    lastTs = ts;
    raw = { w, h, px: new Uint8ClampedArray(buf, 16, w * h * 4) };
    paintedAt = now();
    paintedClock = new Date().toLocaleTimeString('en-GB');
    if (canvas.width !== w || canvas.height !== h) { canvas.width = w; canvas.height = h; }
    compose();
  } finally {
    send('ack');
  }
}
function forgetPicture() {
  release();
  raw = null;
  paintedAt = 0;
  everLocked = false;
  unlockedAt = 0;
}

// Holding a still: a second canvas on top of the picture, which goes on underneath (and into a recording).
let hold = null;                 // { raw, clock, at }: the picture held, and when it came
const heldCanvas = $('held'), heldCtx = heldCanvas.getContext('2d', { alpha: false });
const canHold = () => !!raw && everLocked && !tuning;
function drawHeld() {
  if (!hold) return;
  const { w, h } = hold.raw;
  if (heldCanvas.width !== w || heldCanvas.height !== h) { heldCanvas.width = w; heldCanvas.height = h; }
  heldCtx.putImageData(adjust(hold.raw), 0, 0);
}
function release() {
  hold = null;
  heldCanvas.hidden = true;
}
function toggleHold() {
  if (hold) release();
  else if (canHold()) {
    hold = { raw, clock: paintedClock, at: paintedAt };
    drawHeld();
    heldCanvas.hidden = false;
  }
  render();
}
const ago = (at) => { const n = Math.round((now() - at) / 1000); return n < 100 ? `${n} s ago` : `${Math.round(n / 60)} min ago`; };

const staleAfter = () => Math.max(3, 3 * (num(st.refresh_s) ?? 0)) * 1000;
/** Why what is on the canvas is not live video ('' : it is). */
function notLive() {
  const t = now();
  if (!up) return 'DISCONNECTED';
  if (t - stAt > 5000) return 'RECEIVER NOT ANSWERING';
  if (st.mode === 'error') return 'RECEIVER ERROR';
  if (st.mode === 'scan') return 'SCANNING';
  if (st.mode === 'starting') return 'STARTING';
  if (st.mode === 'idle') return 'STOPPED';
  if (!raw || !everLocked) return 'NO SIGNAL';
  if (unlockedAt && t - unlockedAt > staleAfter()) return 'SIGNAL LOST';
  if (t - paintedAt > staleAfter()) return 'NO NEW PICTURE';
  return '';
}

/** Brightness, contrast and saturation, on the pixels: recordings and stills get them too. */
function adjust({ w, h, px }) {
  if (s.brightness === 100 && s.contrast === 100 && s.saturation === 100) return new ImageData(px, w, h);
  if (adjusted?.width !== w || adjusted.height !== h) adjusted = new ImageData(w, h);
  const out = adjusted.data, lut = new Int16Array(256), sat = Math.round(s.saturation * 2.56);
  for (let i = 0; i < 256; i++) lut[i] = Math.round(((i - 128) * s.contrast / 100 + 128) * s.brightness / 100);
  for (let i = 0, n = w * h * 4; i < n; i += 4) {
    const r = lut[px[i]], g = lut[px[i + 1]], b = lut[px[i + 2]], y = (77 * r + 150 * g + 29 * b) >> 8;
    out[i] = y + (((r - y) * sat) >> 8);
    out[i + 1] = y + (((g - y) * sat) >> 8);
    out[i + 2] = y + (((b - y) * sat) >> 8);
    out[i + 3] = 255;
  }
  return adjusted;
}

const aspect = () => (s.aspect === '16:9' ? 16 / 9 : s.aspect === 'stretch' ? innerWidth / innerHeight : 4 / 3);

/** Everything the canvas shows: the picture, or the picture dimmed and labelled, or the card. */
function compose() {
  const why = notLive(), w = canvas.width, h = canvas.height;
  const old = why && raw && everLocked && s.nosignal === 'dim';
  if (!why || old) ctx.putImageData(adjust(raw), 0, 0);
  if (why) {
    if (old) {
      ctx.fillStyle = 'rgba(0,0,0,.62)';
      ctx.fillRect(0, 0, w, h);
      words(why, 0.075, 0.47);
      words(`last picture ${paintedClock}`, 0.05, 0.57, false);
    } else if (s.nosignal === 'black') {
      ctx.fillStyle = '#000';
      ctx.fillRect(0, 0, w, h);
      words(card(why), 0.075, 0.5, false);
    } else bars(card(why));
  }
  shownKey = why + s.nosignal + card(why);
  copyToClip();
}
// as in the app the card names the chosen channel, or says NO SIGNAL before there is one
const card = (why) => (why === 'NO SIGNAL' && nameOf(s.mhz)) || (why === 'STOPPED' && !s.mhz ? 'NO SIGNAL' : why);

/** Words in the middle of the canvas, their shape kept whatever its pixels are stretched to. */
function words(t, size, at, box = true) {
  const w = canvas.width, h = canvas.height, k = (w / h) / aspect(), px = size * h;
  ctx.save();
  ctx.translate(w / 2, at * h);
  ctx.scale(k, 1);
  ctx.font = `700 ${px}px Roboto, "Noto Sans", Ubuntu, sans-serif`;
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';
  const half = ctx.measureText(t).width / 2 + px * 0.6;
  if (box) { ctx.fillStyle = '#000'; ctx.fillRect(-half, -px * 0.8, 2 * half, px * 1.6); }
  ctx.fillStyle = '#fff';
  ctx.fillText(t, 0, px * 0.05);
  ctx.restore();
}
/** The app's colour bars (native/render/no_signal.cpp), with the words in a black box. */
function bars(t) {
  const w = canvas.width, h = canvas.height, u = w / 7;
  const rect = (c, x0, x1, y0, y1) => { ctx.fillStyle = c; ctx.fillRect(Math.round(x0 * u), Math.round(y0 * h), Math.ceil((x1 - x0) * u), Math.ceil((y1 - y0) * h)); };
  const top = ['#bfbfbf', '#bfbf00', '#00bfbf', '#00bf00', '#bf00bf', '#bf0000', '#0000bf'];
  const mid = ['#0000bf', '#131313', '#bf00bf', '#131313', '#00bfbf', '#131313', '#bfbfbf'];
  top.forEach((c, i) => rect(c, i, i + 1, 0, 0.67));
  mid.forEach((c, i) => rect(c, i, i + 1, 0.67, 0.75));
  let x = 0;
  for (const [to, c] of [[1.25, '#003d66'], [2.5, '#fff'], [3.75, '#400075'], [5, '#131313'], [5.333, '#090909'], [5.667, '#131313'], [6, '#1d1d1d'], [7, '#131313']]) {
    rect(c, x, to, 0.75, 1);
    x = to;
  }
  words(t, t.length <= 4 ? 0.17 : 0.1, 0.5);
}

/** The canvas goes where the picture belongs: the whole screen, or the menu's preview. */
function layout() {
  const full = !isOpen || peeking, box = full ? stage : preview;
  if (canvas.parentNode !== box) box.prepend(canvas, heldCanvas);
  preview.style.height = `${preview.clientWidth / aspect()}px`;
  const W = box.clientWidth, H = box.clientHeight, a = aspect();
  let w = W, h = H;
  if (s.aspect !== 'stretch') { w = Math.min(W, H * a); h = w / a; }
  if (full) { w *= s.size / 100; h *= s.size / 100; }
  for (const c of [canvas, heldCanvas]) Object.assign(c.style, { width: `${w}px`, height: `${h}px`, left: `${(W - w) / 2}px`, top: `${(H - h) / 2}px` });
  if (!full) return;
  // the words and the keys go into the bars beside the picture; with no room there, over it for a few seconds at a time
  const rem = parseFloat(getComputedStyle(document.documentElement).fontSize), bar = (W - w) / 2;
  over = bar < 9 * rem;
  document.body.classList.toggle('over', over);
  place();
  document.body.style.setProperty('--side', `${over ? 10 * rem : Math.min(bar, 10.7 * rem)}px`);
}
let over = false, wokeAt = 0;
/** Over the picture: show the words and the keys (again). */
function wake() {
  wokeAt = now();
  document.body.classList.remove('away');
}

// ---------------------------------------------------------------- status
function onStatus(m) {
  st = m;
  stAt = now();
  if (Array.isArray(m.channels)) {
    reach = new Set(m.channels.filter((c) => c?.ok === true).map((c) => c.name));
  }
  const mhz = num(m.watch_mhz);
  if (tuning && ((m.mode === 'watch' && mhz != null && Math.abs(mhz - tuning.mhz) < 1) || now() - tuning.at > 4000)) tuning = null;
  if (m.mode === 'watch' && !tuning) {
    if (mhz && Math.abs(mhz - s.mhz) >= 1) { // the receiver's own choice (after a scan)
      const c = channelAt(mhz);
      enter(c?.band);
      keep('mhz', c && Math.abs(c.mhz - mhz) < 1 ? c.mhz : mhz);
      forgetPicture();
    }
    if (m.lock === false) unlockedAt ||= now();
    else {
      unlockedAt = 0;
      everLocked = true;
      if (raw && s.recent[0] !== s.mhz) keep('recent', [s.mhz, ...s.recent.filter((f) => f !== s.mhz)].slice(0, 6));
    }
  }
  // a channel from last time is tuned again only when the receiver has nothing to do
  if (!resumed && m.mode && m.mode !== 'starting') {
    resumed = true;
    if (m.mode === 'idle' && s.system === 'hdzero' && !hdzero()) change('system', 'hdzero'); // as last time
    if (!s.fcOsd && setting('osd', '1') === '1') change('osd', '0');
    if (m.mode === 'idle' && s.mhz && !userStopped && !blocked(channelAt(s.mhz, 1)?.name)) tune(s.mhz);
  }
  if (m.mode === 'scan') scanEnded = false;
  else if (scanned === 'scan') scanEnded = true;
  scanned = m.mode;
  takeSpectrum(m.spectrum);
  takeLevel();
  render();
  place(true);
}

/** The signal in four steps. The dB jump with everybody who walks past: the median of 10 s, and a step only when it is clearly over the edge. */
const heardDb = []; let heardOn = null, step = 0;
function takeLevel() {
  const db = st.mode === 'watch' ? num(st.snr_db) : null;
  if (db == null || heardOn !== st.watch_mhz) { heardDb.length = 0; step = 0; heardOn = st.watch_mhz; }
  if (db == null) return;
  heardDb.push(db);
  if (heardDb.length > 20) heardDb.shift();
  const m = [...heardDb].sort((a, b) => a - b)[heardDb.length >> 1];
  if (!step || barsFor(m - 2) > step || barsFor(m + 2) < step) step = barsFor(m);
}
const stepWord = (n) => ['–', 'Bad', 'Weak', 'Good', 'Strong'][n], stepTone = (n) => ['', 'bad', 'mid', 'good', 'good'][n];
const received = () => { const p = num(st.lines_pct); return p == null ? '' : `${Math.round(p)}% of ${hdzero() ? 'pictures' : 'lines'}`; };
const progress = () => (st.scan?.steps ? `Step ${st.scan.step ?? 0} of ${st.scan.steps}` : 'Looking for video') + (num(st.tuned_mhz) == null ? '' : ` · ${Math.round(st.tuned_mhz)} MHz`);
/** The tone, the headline over the preview, the line along the top and its action (MainActivity.menuState). */
function describe() {
  const where = nameOf(tuning?.mhz ?? s.mhz) || 'No channel', said = typeof st.text === 'string' ? st.text : '';
  const why = notLive();
  if (!up) return ['error', 'Disconnected', 'The receiver program is not answering. Trying again by itself.', 'Try now', connect];
  if (now() - stAt > 5000) return ['error', 'Not answering', 'Nothing heard from the receiver for some seconds.'];
  if (!st.mode) return ['busy', 'Connecting', 'Waiting for the receiver.'];
  if (st.mode === 'error') return ['error', 'Receiver error', said || 'The receiver has stopped.', s.mhz ? 'Try again' : '', () => tune(s.mhz)];
  if (now() < noticeUntil) return [noticeTone, where, notice];
  if (st.mode === 'starting') return ['busy', 'Starting the radio', said || 'A few seconds.'];
  if (st.mode === 'scan') return ['busy', 'Scanning', `${progress()}. The picture is paused.`];
  if (st.mode === 'idle') return ['idle', 'Ready', st.found?.length ? 'Pick one of the signals found, or a channel.' : said ? `${said}. Pick a channel, or scan again.` : 'Pick a channel, or scan.'];
  if (why === 'NO NEW PICTURE') return ['warn', where, 'No new picture: what is shown is old.'];
  if (why === 'SIGNAL LOST') return ['warn', where, 'Signal lost: what is shown is old.'];
  if (why || tuning || unlockedAt) return ['busy', where, said && !tuning ? said : 'Looking for a picture…'];
  return ['live', where, [where, st.std || '', st.colour === false ? 'black and white' : '', received(), step ? `${stepWord(step).toLowerCase()} signal` : ''].filter(Boolean).join(' · ')];
}

let action = null;
/** The receiver draws the picture itself, over the canvas, while nothing here has to be on top of it: that saves the browser's 50 ms. */
const ownPicture = new URLSearchParams(location.search).has('own');
let placed = '';
function place(again) {
  if (!ownPicture || !up || ws?.readyState !== 1) return;
  const plain = s.brightness === 100 && s.contrast === 100 && s.saturation === 100;
  let at = '0 0 0 0';
  if (!isOpen && !peeking && !hold && !clip && !tuning && raw && plain && !notLive() && (!over || document.body.classList.contains('away'))) {
    const b = canvas.getBoundingClientRect(), k = devicePixelRatio, x = Math.round(b.left * k), y = Math.round(b.top * k);
    at = `${x} ${y} ${Math.round(b.right * k) - x} ${Math.round(b.bottom * k) - y}`;
  }
  if (at !== placed || again) ws.send(`view ${placed = at}`);
}
function render() {
  let [tone, headline, detail, act, run] = describe();
  const live = tone === 'live', why = notLive(), t = now();
  if (hold && !act && isOpen) { act = 'Release the held picture'; run = toggleHold; }
  action = run ?? null;
  $('dot').className = hold ? 'warn' : tone;
  text($('headline'), hold ? `Held ${hold.clock}` : live || tone === 'done' ? '' : headline);
  text($('detail'), detail);
  $('wordmark').hidden = !!detail;
  text($('action'), act || '');
  $('action').hidden = !act;
  $('status').classList.toggle('quiet', live || !detail);

  // beside the picture
  const pct = why ? null : num(st.lines_pct), osd = s.osd && up && st.mode === 'watch';
  $('osd').hidden = !osd;
  if (osd) {
    text($('osd-ch'), nameOf(s.mhz));
    text($('osd-mhz'), `${Math.round(s.mhz)} MHz`);
    text($('osd-snr'), stepWord(step));
    $('osd-snr').className = $('osd-bars').className = stepTone(step);
    const n = step;
    if (+$('osd-bars').dataset.n !== n) { $('osd-bars').dataset.n = n; $('osd-bars').replaceChildren(signalBars(n)); }
    text($('osd-of'), `of ${hdzero() ? 'pictures' : 'lines'} received`);
    text($('osd-ref'), pct == null ? '–' : `${Math.round(pct)}%`);
    $('osd-ref').className = pct == null ? '' : pct >= 95 ? 'good' : pct >= 80 ? 'mid' : 'bad';
  }
  if (shownKey !== why + s.nosignal + card(why)) compose();
  clipFollows(why);
  const length = clip ? Math.floor((t - clip.since) / 1000) : 0, clock = `${Math.floor(length / 60)}:${String(length % 60).padStart(2, '0')}`;
  $('record').hidden = !clip; // here it only stops: a recording is started on the Recording tab, not by a stray touch
  $('record').classList.toggle('on', !!clip);
  $('record').setAttribute('aria-label', 'Stop recording');
  text($('record-text'), `Stop ${clock}`);
  $('key-hold').disabled = !hold && !canHold();
  $('key-hold').setAttribute('aria-pressed', !!hold);
  text($('hold-text'), hold ? 'Release' : 'Hold');
  $('key-save').hidden = !hold;
  // out of the way of the picture, but never what tells an old picture from a live one
  const away = over && !isOpen && t - wokeAt > 5000 && (hold || !why);
  document.body.classList.toggle('away', away);
  const recording = clip && away;
  $('mark').hidden = !(hold || recording);
  $('mark').classList.toggle('rec', !hold && !!recording);
  if (hold) { text($('mark-head'), 'Held'); text($('mark-text'), `${hold.clock}${over ? ' · ' : '\n'}${ago(hold.at)}`); }
  else if (recording) { text($('mark-head'), 'Recording'); text($('mark-text'), clock); }
  if (isOpen) pages[s.tab].render();
  place();
}

// ---------------------------------------------------------------- stills and recordings
let clip = null; // { rec, chunks, canvas, ctx, since }
let liveSince = 0, goneSince = 0, autoDone = false;
const stamp = () => {
  const d = new Date(), p = (n) => String(n).padStart(2, '0');
  return `${d.getFullYear()}${p(d.getMonth() + 1)}${p(d.getDate())}-${p(d.getHours())}${p(d.getMinutes())}${p(d.getSeconds())}`;
};
function download(blob, ext) {
  const a = el('a');
  a.href = URL.createObjectURL(blob);
  a.download = `fpv-${nameOf(s.mhz) || 'none'}-${stamp()}.${ext}`;
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 30000);
  log(`saved ${a.download}, ${(blob.size / 1e6).toFixed(1)} MB`);
  tell(`Saving ${a.download} to the download folder`, 'done');
  render();
}
/** A canvas in the picture's true shape (the frames' own pixels are not square). */
function shaped() {
  const c = el('canvas'), h = canvas.height;
  c.width = Math.round(h * aspect() / 2) * 2;
  c.height = h & ~1; // H.264 takes only even sizes
  return c;
}
function still() {
  const c = shaped();
  c.getContext('2d').drawImage(hold ? heldCanvas : canvas, 0, 0, c.width, c.height);
  c.toBlob((b) => b && download(b, 'png'), 'image/png');
}
// The Switch's Chromium 126 crashes as a whole in its VP8 encoder; H.264 works there. So VP8 and VP9 only on a machine
// known not to be ARM Linux. (The user agent string says x86_64 on ARM too; the architecture has to be asked for.)
let vpSafe = false;
navigator.userAgentData?.getHighEntropyValues(['architecture', 'platform'])
  .then((v) => { vpSafe = v.architecture === 'x86' || ['Windows', 'macOS'].includes(v.platform); render(); }).catch(() => {});
function clipType() {
  if (!window.MediaRecorder) return null;
  const h264 = [['video/mp4;codecs=avc1', 'mp4'], ['video/x-matroska;codecs=avc1', 'mkv'], ['video/webm;codecs=h264', 'webm']];
  const vp = [['video/webm;codecs=vp8', 'webm'], ['video/webm;codecs=vp9', 'webm']];
  return [...h264, ...(vpSafe ? vp : [])].find(([t]) => MediaRecorder.isTypeSupported(t)) ?? null;
}
function record() {
  if (clip) return clip.rec.stop();
  const [type, ext] = clipType() ?? [];
  if (!type) { tell('Recording is not available'); return render(); }
  const c = shaped(), chunks = [];
  try {
    const rec = new MediaRecorder(c.captureStream(), { mimeType: type, videoBitsPerSecond: 4e6 });
    rec.ondataavailable = (e) => e.data.size && chunks.push(e.data);
    rec.onerror = (e) => log(`recording: ${e.error?.message ?? 'failed'}`);
    rec.onstop = () => {
      clip = null;
      if (chunks.length) download(new Blob(chunks, { type: type.split(';')[0] }), ext);
      render();
    };
    clip = { rec, canvas: c, ctx: c.getContext('2d', { alpha: false }), since: now() };
    log(`recording as ${type}`);
    rec.start(1000);
    copyToClip();
  } catch (e) {
    clip = null;
    tell(`Recording did not start: ${e.message}`);
  }
  render();
}
function copyToClip() {
  if (clip) clip.ctx.drawImage(canvas, 0, 0, clip.canvas.width, clip.canvas.height);
}
/** Auto-record and Auto-stop, as the app has them. */
function clipFollows(why) {
  const t = now();
  if (why) { liveSince = 0; goneSince ||= t; } else { goneSince = 0; liveSince ||= t; }
  if (why && t - goneSince > 10000) autoDone = false;
  if (clip && s.autoStop && goneSince && t - goneSince > 10000) clip.rec.stop();
  if (!clip && s.autoRecord && liveSince && !autoDone && t - liveSince > 1000) { autoDone = true; record(); }
}

// ---------------------------------------------------------------- widgets (Widgets.kt)
function seg(label, options, get, pick, cls = '') {
  const e = el('div', `seg ${cls}`);
  e.setAttribute('role', 'radiogroup');
  e.setAttribute('aria-label', label);
  e.style.setProperty('--n', options.length);
  const bs = options.map(([v, t]) => {
    const b = el('button', '', t);
    b.setAttribute('role', 'radio');
    b.onclick = () => { if (get() !== v) { pick(v); sync(); } };
    e.append(b);
    return b;
  });
  function sync() {
    const i = options.findIndex(([v]) => v === get());
    e.classList.toggle('none', i < 0);
    e.style.setProperty('--i', Math.max(0, i));
    bs.forEach((b, k) => b.setAttribute('aria-checked', k === i));
  }
  sync();
  return Object.assign(e, { sync });
}
const row = (title, detail, control) => el('div', 'row', el('div', 'words', el('b', '', title), el('small', '', detail)), control);
/** An on/off setting: the whole row works it. */
function toggle(title, detail, get, set) {
  const e = el('button', 'row', el('div', 'words', el('b', '', title), el('small', '', detail)), el('span', 'toggle'));
  e.setAttribute('role', 'switch');
  const sync = () => e.setAttribute('aria-checked', get());
  e.onclick = () => { set(!get()); sync(); };
  sync();
  return Object.assign(e, { sync });
}
/** A percentage; while it is dragged all but its row steps aside, so that the picture can be seen changing. */
function slider(title, key, min, max, apply) {
  const input = el('input'), e = row(title, '', input);
  Object.assign(input, { type: 'range', min, max, step: 1, value: s[key] });
  input.setAttribute('aria-label', title);
  const sync = () => {
    input.value = s[key];
    input.style.setProperty('--v', `${(s[key] - min) / (max - min) * 100}%`);
    text(e.querySelector('small'), `${s[key]}%`);
  };
  let down = false;
  input.onpointerdown = () => { down = true; };
  input.oninput = () => {
    const v = +input.value;
    s[key] = Math.abs(v - 100) < 3 ? 100 : v;
    sync();
    if (down) peek(e);
    apply();
  };
  const done = () => { down = false; keep(key, s[key]); peek(null); };
  input.onchange = input.onpointerup = input.onpointercancel = input.onblur = done;
  sync();
  return Object.assign(e, { sync });
}
function peek(e) {
  if (peeking === !!e) return;
  peeking = !!e;
  document.querySelector('.held')?.classList.remove('held');
  e?.classList.add('held');
  document.body.classList.toggle('peek', peeking);
  layout();
}
const pill = (t, run) => { const b = el('button', 'pill', t); b.onclick = run; return b; };
// HDZero needs about 13 dB, and more than 20 makes no better picture; analog gets better all the way
const barsFor = (snr) => (hdzero() ? (snr >= 20 ? 4 : snr >= 16 ? 3 : snr >= 13 ? 2 : 1) : snr >= 35 ? 4 : snr >= 25 ? 3 : snr >= 15 ? 2 : 1);
function signalBars(n) {
  const e = el('span', 'bars');
  for (let i = 0; i < 4; i++) e.append(el('i', i < n ? 'l' : ''));
  return e;
}
/** A row of channels as chips ([mhz, snr or null] each), made again only when they change. */
function chips(items) {
  const e = el('div', 'chips');
  let shown = '';
  e.sync = () => {
    const list = items().map(([mhz, snr]) => [mhz, nameOf(mhz), snr, Math.abs(mhz - s.mhz) < 1 && st.mode === 'watch']), key = JSON.stringify(list);
    if (key === shown) return list.length;
    shown = key;
    e.replaceChildren(...list.map(([mhz, name, snr, on]) => {
      const c = el('button', `chip${on ? ' on' : ''}`, el('b', '', name));
      if (name !== `${Math.round(mhz)}`) c.append(el('span', '', `${Math.round(mhz)}`));
      if (snr != null) c.append(signalBars(barsFor(snr)));
      c.setAttribute('aria-label', `${name}, ${Math.round(mhz)} megahertz${snr == null ? '' : `, ${Math.round(snr)} decibels`}`);
      c.onclick = () => pickSignal(mhz);
      return c;
    }));
    return list.length;
  };
  return e;
}
const foundItems = () => found().map((f) => [f.mhz, num(f.snr) == null ? null : Math.round(f.snr)]);
/** Channels that had a picture before, the last first; not those already among the signals found. */
const recentItems = () => s.recent.filter((m) => !blocked(channelAt(m, 1)?.name) && !found().some((f) => Math.abs(f.mhz - m) < 4)).map((m) => [m, null]);
const found = () => (Array.isArray(st.found) ? st.found : []).filter((f) => f && num(f.mhz) > 0).sort((a, b) => (b.snr ?? 0) - (a.snr ?? 0));
function pickSignal(mhz) {
  const c = channelAt(mhz);
  if (c && !blocked(c.name)) tune(c.mhz, c.band);
  else tune(Math.round(mhz));
}
const radioReady = () => up && ['idle', 'watch', 'scan'].includes(st.mode);

// ---------------------------------------------------------------- pages
function bandPicker() {
  const e = seg('Band', [['U', 'All'], ...BANDS.map(([b]) => [b, b])], () => s.band, (b) => { keep('band', b); render(); }, 'bands');
  const sync = e.sync;
  e.sync = () => {
    sync();
    BANDS.forEach(([b], i) => e.children[i + 1].classList.toggle('dead', dead(b)));
  };
  return e;
}
const dead = (band) => band !== 'U' && chans(band).every((c) => blocked(c.name));

/** Scan and Stop, and beside them how far the scan is, or how strong the channel is heard. */
function scanFoot(...more) {
  const go = pill('Scan', () => scan()), stop = pill('Stop', () => { userStopped = true; tuning = null; send('stop'); });
  const words = el('span'), value = el('b'), bar = el('i'), meter = el('div', 'meter', el('div', '', words, value), el('div', 'track', bar)), e = el('div', 'foot', go, stop, meter, ...more);
  e.sync = () => {
    const busy = st.mode === 'scan', n = st.mode === 'watch' ? step : 0;
    go.disabled = !radioReady();
    go.classList.toggle('primary', st.mode === 'idle');
    text(go, busy ? 'Stop scan' : 'Scan');
    stop.hidden = st.mode !== 'watch';
    meter.hidden = !busy && (!n || more.length > 0); // beside the spectrum only a scan needs it
    if (busy) {
      const [n, of] = [num(st.scan?.step) ?? 0, num(st.scan?.steps) ?? 0];
      text(words, num(st.tuned_mhz) == null ? 'Scanning' : `Scanning ${Math.round(st.tuned_mhz)} MHz`);
      text(value, of ? `${n} of ${of}` : '');
      bar.style.width = `${of ? clamp(n / of, 0, 1) * 100 : 0}%`;
      meter.className = 'meter';
    } else if (n) {
      text(words, `${nameOf(s.mhz)} signal`);
      text(value, stepWord(n));
      bar.style.width = `${n * 25}%`;
      meter.className = `meter ${stepTone(n)}`;
    }
    for (const m of more) m.sync();
  };
  return e;
}
let scanned = '', scanEnded = false; // the last mode, and whether a scan has been completed here
function foundWords() {
  if (st.mode === 'scan') return 'Nothing yet';
  if (!up) return 'Shows once the receiver answers';
  if (scanEnded) return 'The last scan found no video';
  return hdzero() ? 'Scan looks for HDZero on its 12 channels' : reach ? `Scan looks for video on the ${reach.size} channels within reach` : 'Scan looks for video';
}

function channelPage() {
  const system = seg('Video system', [['analog', 'Analog'], ['hdzero', 'HDZero']], () => setting('system', 'analog'), (v) => {
    if (st.mode === 'watch') forgetPicture();
    keep('system', v);
    change('system', v);
  });
  const long = el('span'), picker = bandPicker(), grid = el('div', 'tiles'), foot = scanFoot(), none = el('p', 'note');
  const sigs = chips(foundItems), say = el('span', 'say'), last = chips(recentItems), lastRow = el('div', 'list', el('h3', '', 'Recent'), last);
  const tiles = [];
  const tile = (i) => tiles[i] ??= (() => {
    const b = el('b'), f = el('small'), sig = el('span'), t = el('button', 'tile', el('span', '', b, f), sig);
    t.onclick = () => tune(t.ch.mhz, t.ch.band);
    grid.append(t);
    return Object.assign(t, { b, f, sig, n: -1 });
  })();
  return {
    title: 'Channel', nodes: [row('Video system', 'What the transmitter sends. HDZero is digital, 720p', system), el('div', 'head', long, picker), none, grid, foot, el('div', 'list', el('h3', '', 'Found'), say, sigs), lastRow],
    render() {
      const list = chans(s.band), heard = found(), all = s.band === 'U';
      text(long, all ? 'All within reach' : BANDS.find(([b]) => b === s.band)[1] + (dead(s.band) ? ': none within reach' : ''));
      picker.sync();
      system.sync();
      const t = list.length ? '' : reach ? 'The receiver names no channel it can tune.' : 'The channels show once the receiver answers.';
      text(none, t);
      none.hidden = !t;
      grid.classList.toggle('all', all);
      grid.classList.toggle('many', list.length > 10);
      list.forEach((ch, i) => {
        const t = tile(i), no = blocked(ch.name);
        t.hidden = false;
        t.ch = ch;
        text(t.b, ch.name);
        text(t.f, no ? `${ch.mhz} · out of reach` : `${ch.mhz}`);
        t.disabled = no;
        const on = !no && Math.abs(ch.mhz - s.mhz) < 1, sig = heard.find((f) => Math.abs(f.mhz - ch.mhz) < 4), n = sig && !no ? barsFor(num(sig.snr) ?? 0) : 0;
        t.classList.toggle('on', on);
        t.setAttribute('aria-pressed', on);
        if (t.n !== n) { t.n = n; t.sig.replaceChildren(...(n ? [signalBars(n)] : [])); }
      });
      tiles.slice(list.length).forEach((t) => { t.hidden = true; });
      foot.sync();
      say.hidden = sigs.sync() > 0;
      text(say, foundWords());
      lastRow.hidden = !last.sync();
    },
  };
}

function viewPage() {
  const look = () => { layout(); compose(); render(); };
  const controls = [
    row('Aspect ratio', "The camera's. Stretch fills the screen", seg('Aspect ratio', [['4:3', '4:3'], ['16:9', '16:9'], ['stretch', 'Stretch']], () => s.aspect, (v) => { keep('aspect', v); look(); })),
    slider('Size', 'size', 50, 150, layout),
    toggle('Info beside the picture', 'Channel, signal and lines received while the menu is closed. With no room beside it: over it for 5 s after a tap', () => s.osd, (v) => { keep('osd', v); render(); }),
    row('When the picture stops', 'Last picture: dimmed, with the time it is from. A channel with no signal shows the bars', seg('When the picture stops', [['dim', 'Last picture'], ['bars', 'Bars'], ['black', 'Black']], () => s.nosignal, (v) => { keep('nosignal', v); look(); })),
  ];
  return { title: 'View', nodes: controls, render() {} };
}

function picturePage() {
  const host = (k) => [() => setting(k, '0') === '1', (v) => change(k, v ? '1' : '0')];
  const redraw = () => requestAnimationFrame(() => { compose(); drawHeld(); });
  const std = seg('Standard', [['auto', 'Auto'], ['ntsc', 'NTSC'], ['pal', 'PAL']], () => setting('std', 'auto'), (v) => change('std', v));
  const live = [
    toggle('Colour', 'Off: black and white, with less processing', ...host('colour')),
    toggle('Comb filter', 'A sharper picture with no rainbow fringes on text and fine detail. Off saves processing', ...host('comb')),
    toggle('Fast picture', 'New pictures about twice as often, with half the detail from top to bottom', ...host('fast')),
    toggle('Smooth lines', 'A steady picture with clean diagonals instead of stair steps', ...host('smooth')),
  ];
  const stdRow = row('Standard', 'Auto follows the camera', std);
  const fc = toggle('Flight controller\'s display', 'Battery, warnings and the rest of Betaflight\'s OSD, drawn into the picture', () => setting('osd', '1') === '1', (v) => { keep('fcOsd', v); change('osd', v ? '1' : '0'); });
  const sliders = [['Brightness', 'brightness'], ['Contrast', 'contrast'], ['Saturation', 'saturation']].map(([t, k]) => slider(t, k, k === 'saturation' ? 0 : 50, k === 'saturation' ? 200 : 150, redraw));
  const reset = row('Reset the picture', 'Brightness, contrast and saturation back to 100%', pill('Reset', () => {
    for (const k of ['brightness', 'contrast', 'saturation']) keep(k, 100);
    sliders.forEach((e) => e.sync());
    redraw();
  }));
  return {
    title: 'Picture', nodes: [...live, stdRow, fc, ...sliders, reset],
    render() {
      for (const e of [...live, stdRow]) e.hidden = hdzero(); // those work on analog video only
      fc.hidden = !hdzero(); // in analog video it is part of the camera's picture
      live.forEach((e) => e.sync());
      fc.sync();
      std.sync();
      const grey = !hdzero() && setting('colour', '0') === '1' && st.colour === false, words = live[0].querySelector('small');
      text(words, grey ? 'On, but the picture is black and white: the receiver gets no colour out of this signal at present' : 'Off: black and white, with less processing');
      words.classList.toggle('warn', grey);
      text(sliders[2].querySelector('b'), grey ? 'Saturation (no effect without colour)' : 'Saturation');
    },
  };
}

const lines = [];
let logDirty = false;
function log(t) {
  lines.push(`${new Date().toLocaleTimeString('en-GB')} ${t}`);
  if (lines.length > 200) lines.shift();
  logDirty = true;
}
function signalPage() {
  const ant = seg('Antenna', [['auto', 'Auto'], ['0', 'A'], ['1', 'B']], () => setting('antenna', 'auto'), (v) => change('antenna', v));
  const nums = el('div', 'nums'), cell = {};
  for (const [k, t] of [['snr', 'SNR'], ['lock', 'Lock'], ['std', 'Standard'], ['tuned', 'Tuned to'], ['ref', 'Lines received'], ['pcs', 'Pieces a second'], ['fps', 'Repaints a second']])
    nums.append(el('div', '', el('small', '', t), cell[k] = el('b', '', '–')));
  const said = el('p', 'note'), out = el('pre');
  out.id = 'log';
  const note = el('p', 'note', 'Lines received: how much of the picture arrives new, over the last 2 seconds. The SNR jumps when people move in the room; that is normal. Do not fly by this picture: its delay has not been measured.');
  const about = el('p', 'note', 'About: this menu is fpvDROID\'s (github.com/Auburn/fpvDROID, forked from gilankpam/kepyur), rebuilt as a web page. GPL-2.0-only.');
  return {
    title: 'Signal', nodes: [row('Antenna', 'Auto uses the one with the cleaner signal', ant), nums, said, note, out, about],
    render() {
      ant.sync();
      const f = (v, d, u = '') => (num(v) == null ? '–' : v.toFixed(d) + u), on = num(st.antenna);
      text(cell.snr, f(st.snr_db, 1, ' dB'));
      text(cell.lock, st.lock == null ? '–' : st.lock ? 'Yes' : 'No');
      text(cell.std, st.std ? `${st.std}${st.colour === false ? ' b/w' : ''}` : '–');
      text(cell.tuned, num(st.tuned_mhz) == null ? '–' : `${+st.tuned_mhz.toFixed(1)}${on == null ? '' : on ? ' · B' : ' · A'}`);
      text(cell.ref, f(st.lines_pct, 1, '%'));
      text(cell.pcs, f(st.pieces_s, 0));
      text(cell.fps, f(st.fps, 1));
      text(said, st.text || '');
      said.hidden = !st.text;
      said.classList.toggle('warn', st.mode === 'error');
      if (logDirty) {
        logDirty = false;
        const end = out.scrollTop + out.clientHeight >= out.scrollHeight - 20;
        out.textContent = lines.join('\n');
        if (end) out.scrollTop = out.scrollHeight;
      }
    },
  };
}

function recordingPage() {
  const save = pill('Save a still', still), rec = pill('Record', record), state = row('Record', '', rec), stillRow = row('Still picture', '', save);
  return {
    title: 'Recording',
    nodes: [
      stillRow, state,
      toggle('Auto-record', 'Start after a second of picture', () => s.autoRecord, (v) => { autoDone = false; keep('autoRecord', v); }),
      toggle('Auto-stop', 'Save the clip once the picture has been gone for 10 s', () => s.autoStop, (v) => keep('autoStop', v)),
      el('p', 'note', 'Files go to the browser\'s download folder. A clip is kept in memory until it is stopped.'),
    ],
    render() {
      const none = !!notLive();
      save.disabled = !raw;
      text(stillRow.querySelector('small'), hold ? `The picture held at ${hold.clock}, as a PNG` : 'The picture as it is now, as a PNG');
      const type = clipType();
      rec.disabled = !clip && (none || !type);
      text(rec, clip ? 'Stop' : 'Record');
      const t = clip ? Math.floor((now() - clip.since) / 1000) : 0;
      text(state.querySelector('small'), clip ? `Recording, ${Math.floor(t / 60)}:${String(t % 60).padStart(2, '0')}` : type ? `An ${type[1].toUpperCase()} clip with no sound, at the rate the picture changes`.replace('An WEBM', 'A WebM') : 'Recording is not available in this browser');
    },
  };
}

// ---------------------------------------------------------------- spectrum (SpectrumPage.kt, SpectrumView.kt)
let liveSpec = null;       // { lo, hi, db }: what the receiver hears now, dB over the noise floor
const bandDb = new Map();  // half-MHz step -> dB, stitched from every stretch heard so far
function takeSpectrum(sp) {
  const c = num(sp?.center_mhz), w = num(sp?.span_mhz);
  if (c == null || !w || !Array.isArray(sp.db) || sp.db.length < 8) return;
  const known = sp.db.filter((v) => num(v) != null).sort((a, b) => a - b);
  if (!known.length) return;
  const floor = known[Math.floor(known.length * 0.2)], n = sp.db.length;
  const db = sp.db.map((v) => (num(v) == null ? NaN : v - floor));
  liveSpec = { lo: c - w / 2, hi: c + w / 2, db };
  for (let i = Math.floor(n * 0.05); i < n * 0.95; i++) bandDb.set(Math.round((liveSpec.lo + (i + 0.5) * w / n) * 2), db[i]);
}
/** Rows for labels laid left to right (SpectrumView.twoRows; a third for the channels a few MHz apart in All). */
function rowsFor(labels, gap) {
  const ends = [-1e9, -1e9, -1e9];
  return labels.map(([x, half]) => {
    const fits = ends.findIndex((e) => x - half >= e + gap), r = fits < 0 ? ends.indexOf(Math.min(...ends)) : fits;
    ends[r] = x + half;
    return r;
  });
}
function spectrumPage() {
  const span = seg('Span', [['live', 'Tuned'], ['band', 'Whole band']], () => s.span, (v) => { keep('span', v); draw(); });
  const picker = bandPicker(), graph = el('canvas'), g = graph.getContext('2d');
  const foot = scanFoot(chips(foundItems));
  foot.classList.add('slim');
  graph.id = 'graph';
  let geo = null, drawn = '';
  const range = () => {
    if (s.span === 'band' && s.band === 'U' && reach?.size) { const l = chans('U'); return [l[0].mhz - 20, l.at(-1).mhz + 20]; }
    if (s.span === 'band') return s.band === 'L' ? [5340, 5640] : [5635, 5955];
    if (liveSpec) return [liveSpec.lo, liveSpec.hi];
    return s.mhz ? [s.mhz - 20, s.mhz + 20] : [5780, 5820];
  };
  function draw() {
    const dp = parseFloat(getComputedStyle(document.documentElement).fontSize) / 10, R = window.devicePixelRatio || 1;
    const W = graph.clientWidth, H = graph.clientHeight;
    if (!W || !H) return;
    if (graph.width !== Math.round(W * R) || graph.height !== Math.round(H * R)) { graph.width = Math.round(W * R); graph.height = Math.round(H * R); }
    g.setTransform(R, 0, 0, R, 0, 0);
    g.clearRect(0, 0, W, H);
    const [lo, hi] = range(), x = (m) => (m - lo) / (hi - lo) * W, font = (px, w = 400) => `${w} ${px * dp}px Roboto, "Noto Sans", Ubuntu, sans-serif`;
    const all = (s.span === 'band' ? chans(s.band) : ALL).filter((c) => c.mhz >= lo && c.mhz <= hi).sort((a, b) => a.mhz - b.mhz);
    const chosen = (c) => Math.abs(c.mhz - s.mhz) < 1, sigs = found().filter((f) => f.mhz >= lo && f.mhz <= hi);
    const lit = (c) => sigs.some((f) => Math.abs(f.mhz - c.mhz) < 4);
    g.font = font(13.5, 500);
    const half = (c) => g.measureText(c.name).width / 2;
    const rows = rowsFor(all.map((c) => [x(c.mhz), half(c) + (chosen(c) ? 7 * dp : 0)]), 6 * dp);
    const bottom = H - (43 + 17 * Math.max(0, ...rows)) * dp, top = dp;
    // the scale: at least 30 dB, else the peak and a little room, in steps of 10
    let pts = [];
    if (s.span === 'live') pts = liveSpec ? liveSpec.db.map((v, i) => [liveSpec.lo + (i + 0.5) * (hi - lo) / liveSpec.db.length, v]) : [];
    else for (let k = lo * 2; k <= hi * 2; k++) pts.push([k / 2, bandDb.get(k) ?? NaN]);
    const peak = pts.reduce((m, [, v]) => (v > m ? v : m), 0), topDb = clamp(Math.ceil((peak + 4) / 10) * 10, 30, 80);
    const y = (v) => bottom - clamp((v + 5) / (topDb + 5), 0, 1.04) * (bottom - top - 10 * dp);
    g.save();
    g.beginPath();
    g.roundRect(0.5, top, W - 1, bottom - top, 14 * dp);
    g.fillStyle = 'rgba(255,255,255,.086)';
    g.fill();
    g.clip();
    if (s.span === 'band' && liveSpec && up) { // the stretch being heard now
      g.fillStyle = 'rgba(255,255,255,.07)';
      g.fillRect(x(liveSpec.lo), top, x(liveSpec.hi) - x(liveSpec.lo), bottom - top);
    }
    g.font = font(12);
    g.textAlign = 'right';
    for (let v = 10; v < topDb; v += 10) {
      g.fillStyle = 'rgba(255,255,255,.055)';
      g.fillRect(0, y(v), W, 1);
      g.fillStyle = 'rgba(255,255,255,.59)';
      g.fillText(`${v} dB`, W - 10 * dp, y(v) - 4 * dp);
    }
    for (const c of all) {
      g.fillStyle = chosen(c) ? 'rgba(255,255,255,.43)' : lit(c) ? 'rgba(61,220,180,.35)' : 'rgba(255,255,255,.08)';
      g.fillRect(x(c.mhz) - dp / 2, top, dp, bottom - top);
    }
    // the spectrum: a filled line, broken where nothing has been heard
    const runs = [];
    let run = null;
    for (const [m, v] of pts) {
      if (Number.isNaN(v)) { run = null; continue; }
      if (!run) runs.push(run = []);
      run.push([x(m), y(v)]);
    }
    if (runs.length) {
      const fill = g.createLinearGradient(0, y(topDb), 0, bottom);
      fill.addColorStop(0, 'rgba(61,220,180,.47)');
      fill.addColorStop(1, 'rgba(61,220,180,.04)');
      g.lineWidth = 1.6 * dp;
      g.lineJoin = 'round';
      g.strokeStyle = 'rgb(61,220,180)';
      for (const r of runs) {
        const p = new Path2D();
        r.forEach(([px, py], i) => (i ? p.lineTo(px, py) : p.moveTo(px, py)));
        g.stroke(p);
        p.lineTo(r.at(-1)[0], bottom);
        p.lineTo(r[0][0], bottom);
        g.fillStyle = fill;
        g.fill(p);
      }
    } else {
      g.fillStyle = 'rgba(255,255,255,.76)';
      g.textAlign = 'center';
      g.font = font(13);
      g.fillText(radioReady() ? (s.span === 'band' ? 'Press Scan to look at the band' : 'Pick a channel to see around it') : 'The spectrum shows once the radio is running', W / 2, (top + bottom) / 2);
    }
    g.restore();
    g.strokeStyle = 'rgba(255,255,255,.118)';
    g.lineWidth = 1;
    g.beginPath();
    g.roundRect(0.5, top, W - 1, bottom - top, 14 * dp);
    g.stroke();
    g.textAlign = 'center';
    all.forEach((c, i) => {
      const base = bottom + (18 + rows[i] * 17) * dp, no = blocked(c.name);
      g.font = font(13.5, lit(c) || chosen(c) ? 500 : 400);
      const hw = half(c), cx = clamp(x(c.mhz), hw + 2 * dp, W - hw - 2 * dp);
      if (chosen(c)) {
        g.fillStyle = 'rgba(255,255,255,.92)';
        g.beginPath();
        g.roundRect(cx - hw - 7 * dp, base - 13 * dp, 2 * hw + 14 * dp, 17.5 * dp, 9 * dp);
        g.fill();
      }
      g.fillStyle = no ? 'rgba(255,255,255,.25)' : chosen(c) ? 'rgb(16,18,22)' : lit(c) ? 'rgb(61,220,180)' : 'rgba(255,255,255,.59)';
      g.fillText(c.name, cx, base);
    });
    g.font = font(12);
    g.fillStyle = 'rgba(255,255,255,.59)';
    const step = hi - lo > 100 ? 50 : 10;
    for (let f = Math.ceil(lo / step) * step; f <= hi; f += step) {
      const hw = g.measureText(`${f}`).width / 2;
      if (x(f) - hw >= 0 && x(f) + hw <= W) g.fillText(`${f}`, x(f), H - 3 * dp);
    }
    geo = { W, bottom, lo, hi, all, sigs };
  }
  // on the names, the channel under the finger; on the plot, a signal near the finger first
  graph.onclick = (e) => {
    if (!geo) return;
    const m = geo.lo + e.offsetX / geo.W * (geo.hi - geo.lo), near = (l) => [...l].sort((a, b) => Math.abs(a.mhz - m) - Math.abs(b.mhz - m))[0];
    const reach = (geo.hi - geo.lo) / 32, sig = e.offsetY < geo.bottom ? near(geo.sigs) : null;
    if (sig && Math.abs(sig.mhz - m) <= reach) return pickSignal(sig.mhz);
    const c = near(geo.all.filter((k) => !blocked(k.name)));
    if (c) tune(c.mhz, c.band);
  };
  return {
    title: 'Spectrum', nodes: [el('div', 'head', span, picker), graph, foot],
    render() {
      picker.sync();
      picker.style.visibility = s.span === 'band' ? '' : 'hidden';
      foot.sync();
      const key = [stAt, up, st.mode, s.mhz, s.band, s.span, reach?.size, innerWidth, innerHeight].join();
      if (key !== drawn) { drawn = key; draw(); }
    },
  };
}

// ---------------------------------------------------------------- the menu
const pages = [channelPage(), spectrumPage(), viewPage(), picturePage(), signalPage(), recordingPage()];
const fade = (p) => $('card').classList.toggle('more', p.scrollTop + p.clientHeight < p.scrollHeight - 4);
pages.forEach((p, i) => {
  p.box = el('section', 'page', ...p.nodes);
  p.box.onscroll = () => fade(p.box);
  $('card').append(p.box);
  p.tab = el('button', '', p.title);
  p.tab.setAttribute('role', 'tab');
  p.tab.onclick = () => showTab(i);
  $('tabs').append(p.tab);
});
function showTab(i) {
  peek(null);
  keep('tab', pages[i] ? i : 0);
  pages.forEach((p, k) => { p.box.hidden = k !== s.tab; p.tab.setAttribute('aria-selected', k === s.tab); });
  render();
  fade(pages[s.tab].box);
}
function open(on) {
  peek(null);
  isOpen = on;
  document.body.classList.toggle('open', on);
  wake();
  layout();
  render();
}
// over the picture the first tap brings the keys back; else a tap on the picture is the menu
stage.onclick = (e) => {
  if (e.isTrusted && document.body.classList.contains('away')) { wake(); render(); } else open(true);
};
preview.onclick = () => open(false);
$('action').onclick = () => action?.();
$('osd').onclick = $('key-menu').onclick = () => open(true);
$('key-hold').onclick = toggleHold;
$('key-save').onclick = still;
$('record').onclick = () => clip && record();
$('keys').addEventListener('pointerdown', wake);
$('keys').addEventListener('focusin', () => { wake(); render(); });

// quitting
const ask = (on) => { $('dialog').hidden = !on; if (on) $('dlg-no').focus(); };
$('quit').onclick = () => {
  text($('dlg-text'), clip ? 'The picture stops, and the clip being recorded is saved first.' : 'The picture stops and the radio is let go.');
  ask(true);
};
$('dlg-no').onclick = () => ask(false);
$('dialog').onclick = (e) => { if (e.target === $('dialog')) ask(false); };
$('dlg-yes').onclick = () => {
  ask(false);
  clip?.rec.stop();
  quitting = true;
  clearTimeout(retryTimer);
  if (!send('quit')) return stopped();
  setTimeout(() => { if (quitting && ws) ws.close(); }, 3000);
};
function stopped() {
  $('stopped').hidden = false;
  render();
  setTimeout(() => window.close(), 1500); // works where the page has its own app window
}
$('again').onclick = () => { quitting = false; $('stopped').hidden = true; connect(); };

document.addEventListener('contextmenu', (e) => e.preventDefault()); // a long press on the touchscreen
window.addEventListener('resize', () => { layout(); render(); fade(pages[s.tab].box); });

layout();
showTab(s.tab);
connect();
setInterval(render, 1000); // what is only a matter of time: a picture gone old, the clip's length
