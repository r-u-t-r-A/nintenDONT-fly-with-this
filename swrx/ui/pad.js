// Controller and keyboard control of the receiver's page (GPL-2.0-only; credits in index.html).
// It works on what is on the screen (buttons, sliders, roles, a few ids) and knows nothing of app.js.
//
// How a Switch's own controllers reach this page (read in the sources of L4T's kernel, joycond, Chromium 126 and the
// package switch-joystick-mouse; not yet seen on the hardware):
// - Each attached Joy-Con is an input device 057e:2006 or 057e:2007 on a serial line. Chromium leaves those ids to its
//   own HID driver, which cannot see a serial device, so a half alone never shows up here.
// - joycond joins the two into "Nintendo Switch Combined Joy-Cons", 057e:2008. Chromium does not know that id:
//   mapping is "" and the buttons come in the kernel's order (NINTENDO_RAW).
// - switch-joystick-mouse makes X send keys for the same buttons: A Return, B BackSpace, X Escape, D-pad arrows,
//   L Page Up, R Page Down, and moves the mouse with the left stick. So one press arrives twice, as a key and as a
//   button. press() counts it once. The Capture button switches the keys and the mouse off and on.
// - Standard mapping goes by place: 0 is the bottom button, which is B on Nintendo's, 1 the right one, which is A.
//
// Another map: localStorage['swrx-pad'] = '{"<part of the gamepad id, or *>": {"confirm": 0, "back": 1}}'. Values are button
// numbers, lists of them, or null for none. Names: the keys of STANDARD. "stick": false switches the stick off.
// With localStorage['swrx-pad-debug'] = '1' every button pressed is shown with its number.

const STANDARD = { confirm: 0, back: 1, prev: 4, next: 5, menu: 9, up: 12, down: 13, left: 14, right: 15 };
const NINTENDO_STANDARD = { ...STANDARD, confirm: 1, back: 0 };
// B A X Y Capture L R ZL ZR - + Home LS RS up down left right
const NINTENDO_RAW = { confirm: 1, back: 0, prev: 5, next: 6, menu: 10, up: 14, down: 15, left: 16, right: 17 };
// the usual order of a PC pad without a mapping; its D-pad is axes 6 and 7
const OTHER_RAW = { confirm: 0, back: 1, prev: 4, next: 5, menu: 7, hat: 6 };
const KEYS = {
  ArrowUp: 'up', ArrowDown: 'down', ArrowLeft: 'left', ArrowRight: 'right', Enter: 'confirm', NumpadEnter: 'confirm',
  Escape: 'escape', Backspace: 'back', PageUp: 'prev', PageDown: 'next',
};
const DIRS = ['up', 'down', 'left', 'right'];
const REPEAT_AFTER = 400, REPEAT_EVERY = 120, REPEAT_MAX = 6000; // ms
const TWIN = 180;           // a press of the same thing from another source within this is the same press
const TUNE_HOLD = 400;      // left or right held this long changes the channel, once
const YES_AFTER = 500;      // a dialog's buttons do nothing sooner than this
const STICK_ON = 0.6, STICK_OFF = 0.35, STICK_STUCK = 5000;

const $ = (id) => document.getElementById(id);
const now = () => performance.now();
const stored = (k) => { try { return localStorage.getItem(k); } catch { return null; } };

const style = document.createElement('style');
style.textContent = `
[data-pad] { outline: .3rem solid var(--accent, #3ddcb4) !important; outline-offset: -.15rem !important; box-shadow: inset 0 0 0 .35rem #0a0c0f !important; }
input[data-pad] { border-radius: 1rem; box-shadow: none !important; }
.row[data-pad] { border-radius: 1.2rem; box-shadow: none !important; }
#pad-say { position: fixed; z-index: 9; left: 50%; bottom: 8%; transform: translateX(-50%); padding: .8rem 1.8rem; border-radius: 2rem; white-space: nowrap;
  background: rgba(10,12,15,.88); color: #fff; font-size: 1.6rem; font-weight: 500; pointer-events: none; }`;
document.head.append(style);

let sayTimer = 0;
const sayBox = document.createElement('div');
sayBox.id = 'pad-say';
sayBox.hidden = true;
sayBox.setAttribute('role', 'status');
document.body.append(sayBox);
function say(t, ms = 1500) {
  clearTimeout(sayTimer);
  sayBox.textContent = t;
  sayBox.hidden = !t;
  if (t) sayTimer = setTimeout(() => { sayBox.hidden = true; }, ms);
}

// ---------------------------------------------------------------- what can be worked now
const WORKS = 'button, input:not([type=hidden]), select, a[href], [role=button], [role=radio], [role=switch], [role=checkbox], [role=tab], [tabindex]:not([tabindex="-1"])';
const isOpen = () => document.body.classList.contains('open');
function shown(e) {
  if (!e?.isConnected) return false;
  const r = e.getBoundingClientRect();
  return r.width > 0 && r.height > 0 && getComputedStyle(e).visibility === 'visible';
}
/** What has the screen to itself: the dialog, the last page after quitting, or null. */
function modal() {
  for (const e of [$('stopped'), $('dialog'), ...document.querySelectorAll('[role=alertdialog], [role=dialog], dialog[open]')]) if (shown(e)) return e;
  return null;
}
const usable = (e) => !e.disabled && e.getAttribute('aria-disabled') !== 'true' && shown(e);
const targets = () => [...(modal() ?? document.body).querySelectorAll(WORKS)].filter(usable);
const inScope = (e) => shown(e) && (modal() ?? document.body).contains(e);

/** The box that scrolls `e` up and down, if any. */
function scroller(e) {
  for (let p = e?.parentElement; p && p !== document.body; p = p.parentElement)
    if (/auto|scroll/.test(getComputedStyle(p).overflowY) && p.scrollHeight > p.clientHeight + 4) return p;
  return null;
}
const region = (e) => e.closest('#rail, #card, #keys');
const group = (e) => e.closest('[role=radiogroup], [role=tablist]');
const chosen = (l) => l.find((e) => e.getAttribute('aria-checked') === 'true' || e.getAttribute('aria-selected') === 'true');

// ---------------------------------------------------------------- the ring
let cur = null, at = null;     // the control with the ring, and where it was last
let ring = false, watcher = 0, usedAt = 0;
let modalSeen = null, modalAt = 0;

function place(e) {
  if (cur !== e) { settle(); cur?.removeAttribute('data-pad'); }
  cur = e;
  ring = true;
  if (document.activeElement !== e) e.focus({ preventScroll: true });
  e.setAttribute('data-pad', '');
  e.scrollIntoView({ block: 'nearest', inline: 'nearest' });
  at = e.getBoundingClientRect();
  watcher ||= setInterval(look, 400);
}
/** Forget where the ring was, so that start() picks a place. */
function drop() {
  settle();
  cur?.removeAttribute('data-pad');
  cur = null;
}
function unring() {
  settle();
  ring = false;
  cur?.removeAttribute('data-pad');
  clearInterval(watcher);
  watcher = 0;
}
/** Where the ring starts: in a dialog on the harmless button, else where it was, else on the channel or tab in use. */
function start() {
  const m = modal();
  if (m) return shown($('dlg-no')) ? $('dlg-no') : targets()[0] ?? null;
  if (cur && inScope(cur)) return cur;
  const l = targets();
  if (!isOpen()) return l.find((e) => region(e)?.id === 'keys') ?? l[0] ?? null;
  const inCard = l.filter((e) => $('card')?.contains(e));
  return inCard.find((e) => e.classList.contains('on')) ?? chosen(l) ?? inCard[0] ?? l[0] ?? null;
}
/** While the ring shows: follow what the page does (a dialog, a button that went away, the menu closing). */
function look() {
  noteModal();
  if (!ring) return;
  if (!isOpen() && !modal() && now() - usedAt > 5000) return unring();
  if (cur && inScope(cur)) { at = cur.getBoundingClientRect(); return; }
  const l = targets();
  const next = modal() || !at || !cur ? start() : nearest(l, at);
  if (next && (isOpen() || modal())) place(next); else unring();
}
function noteModal() {
  const m = modal();
  if (m !== modalSeen) { modalSeen = m; modalAt = now(); }
}
const middle = (r) => [(r.left + r.right) / 2, (r.top + r.bottom) / 2];
function nearest(l, r) {
  const [x, y] = middle(r), far = (e) => { const [a, b] = middle(e.getBoundingClientRect()); return Math.hypot(a - x, b - y); };
  return l.map((e) => [far(e), e]).sort((a, b) => a[0] - b[0])[0]?.[1] ?? null;
}

/** The control next to the ring in a direction, by where things are on the screen. */
function neighbour(list, dir) {
  const f = cur.getBoundingClientRect(), upDown = dir === 'up' || dir === 'down', [fx, fy] = middle(f);
  let best = null, least = Infinity;
  for (const e of list) {
    if (e === cur) continue;
    const c = e.getBoundingClientRect(), [cx, cy] = middle(c);
    const ahead = dir === 'right' ? c.left - f.right : dir === 'left' ? f.left - c.right : dir === 'down' ? c.top - f.bottom : f.top - c.bottom;
    const slack = Math.min(upDown ? c.height : c.width, upDown ? f.height : f.width) / 2;
    if (ahead < -slack) continue;
    if (upDown && region(e) && region(cur) && region(e) !== region(cur)) continue; // rail and card are side by side
    const aside = upDown ? Math.max(0, c.left - f.right, f.left - c.right) : Math.max(0, c.top - f.bottom, f.top - c.bottom);
    if (!upDown && aside > 0 && region(e) === region(cur)) continue;               // left and right stay in the row
    const score = Math.max(0, ahead) + 3 * aside + 0.2 * (upDown ? Math.abs(cx - fx) : Math.abs(cy - fy));
    if (score < least) { least = score; best = e; }
  }
  const g = best && group(best);
  return g && g !== group(cur) ? chosen(list.filter((e) => g.contains(e))) ?? best : best;
}
function move(dir) {
  const box = scroller(cur), upDown = dir === 'up' || dir === 'down';
  const all = targets().filter((e) => {
    const b = scroller(e);
    if (!b || b === box) return true;
    const [, y] = middle(e.getBoundingClientRect()), r = b.getBoundingClientRect();
    return y > r.top && y < r.bottom;
  });
  let next = null;
  if (box && upDown) { // first the rest of the page the ring is on, also what is only text
    next = neighbour(all.filter((e) => box.contains(e)), dir);
    if (!next) {
      const was = box.scrollTop;
      box.scrollTop += (dir === 'down' ? 0.5 : -0.5) * box.clientHeight;
      if (Math.abs(box.scrollTop - was) > 1) return;
    }
  }
  next ??= neighbour(all, dir);
  if (next) place(next);
}

// ---------------------------------------------------------------- doing things
const isRange = (e) => e?.matches?.('input[type=range]');
let unsaved = null;            // a slider moved but not yet told that it is done
function slide(e, dir) {
  const lo = +(e.min || 0), hi = +(e.max || 100), step = Math.max(+e.step || 1, (hi - lo) / 20), from = +e.value;
  for (let k = 1; k <= 4; k++) { // further if the page pulls it back (it snaps to 100%)
    const to = Math.min(hi, Math.max(lo, from + (dir === 'right' ? k : -k) * step));
    if (to === from) return;
    e.value = to;
    e.dispatchEvent(new Event('input', { bubbles: true }));
    unsaved = e;
    if (+e.value !== from) return;
  }
}
function settle() {
  const e = unsaved;
  unsaved = null;
  e?.dispatchEvent(new Event('change', { bubbles: true }));
}
function openMenu() {
  if (isOpen()) return;
  (shown($('key-menu')) ? $('key-menu') : $('stage'))?.click();
  if (!isOpen()) return;
  drop();
  const e = start();
  if (e) place(e);
}
function closeMenu() {
  if (!isOpen()) return;
  $('preview')?.click();
  if (!isOpen()) unring();
}
function back() {
  const m = modal();
  if (!m) return isOpen() ? closeMenu() : unring();
  if (m === $('stopped')) return;
  if (shown($('dlg-no'))) $('dlg-no').click();
  else m.close?.();
  look();
}
function confirm() {
  if (!isOpen() && !modal() && !ring) return openMenu();
  if (!ring || !cur || !inScope(cur)) { const e = start(); if (e) place(e); return; } // first show what would be pressed
  if (modal() && now() - modalAt < YES_AFTER) return;
  if (isRange(cur)) return;
  const e = cur;
  e.click();
  noteModal();
  if (e.id === 'preview' && !isOpen()) return unring();
  if (modal() || !inScope(e)) { if (modal()) drop(); look(); }
  setTimeout(look, 60);
}
function tab(by) {
  if (!isOpen() || modal()) return;
  const l = [...($('tabs')?.querySelectorAll('[role=tab]') ?? [])].filter(usable), i = l.indexOf(chosen(l));
  if (l.length < 2) return;
  const t = l[(i + by + l.length) % l.length], onRail = ring && l.includes(cur);
  t.click();
  if (onRail) return place(t);
  drop();
  const inCard = targets().filter((e) => $('card')?.contains(e));
  place(inCard.find((e) => e.classList.contains('on')) ?? inCard[0] ?? t);
}

/** The channel before or after this one, with the menu closed. The page keeps its channels up to date only while they
 *  are on the screen, so the menu is opened on them, the neighbour is pressed, and all is put back before anything is
 *  drawn. Anything not as expected: nothing is tuned. */
function step(by) {
  if (isOpen() || modal()) return;
  const tabs = () => [...($('tabs')?.querySelectorAll('[role=tab]') ?? [])];
  const was = chosen(tabs());
  let told = 'Channels are not ready';
  $('stage')?.click();
  if (!isOpen()) return;
  try {
    tabs()[0]?.click();
    const card = $('card'), tiles = () => [...card.querySelectorAll('.tile')].filter(usable), on = (e) => e.classList.contains('on');
    if ([...card.querySelectorAll('button')].some((b) => shown(b) && /^stop scan/i.test(b.textContent.trim()))) { told = 'Scanning'; return; }
    let l = tiles();
    const bands = [...card.querySelectorAll('.bands [role=radio]')].filter(usable), band = chosen(bands);
    if (!l.some(on)) { // another band is being looked at
      for (const b of bands) { b.click(); l = tiles(); if (l.some(on)) break; }
      if (!l.some(on)) { band?.click(); told = 'Pick a channel first'; return; }
    }
    if (l.every(on)) return;
    const from = by > 0 ? l.findLastIndex(on) : l.findIndex(on), t = l[(from + by + l.length) % l.length];
    t.click();
    told = [t.querySelector('b')?.textContent, t.querySelector('small')?.textContent].filter(Boolean).join('  ');
    if (/\d$/.test(told)) told += ' MHz';
  } finally {
    was?.click();
    $('preview')?.click();
    say(told);
  }
}

// ---------------------------------------------------------------- presses, from the keys and the buttons alike
const held = new Map();        // action -> the sources holding it
const last = new Map();        // action -> { t, src }: the last press that counted
let timer = 0, tuneTimer = 0, moving = '';

function press(act, src) {
  const by = held.get(act) ?? held.set(act, new Set()).get(act), other = by.size > 0, l = last.get(act), t = now();
  by.add(src);
  if (other || (l && l.src !== src && t - l.t < TWIN)) return;
  last.set(act, { t, src });
  usedAt = t;
  noteModal();
  if (DIRS.includes(act)) return direct(act, src, t);
  if (act === 'confirm') confirm();
  else if (act === 'back') back();
  else if (act === 'escape') { if (isOpen() || modal() || ring) back(); else openMenu(); }
  else if (act === 'menu') { if (!modal()) (isOpen() ? closeMenu : openMenu)(); }
  else if (act === 'prev') tab(-1);
  else if (act === 'next') tab(1);
}
function release(act, src) {
  const by = held.get(act);
  if (!by?.delete(src) || by.size) return;
  if (act === moving) stopMoving();
}
function stopMoving() {
  clearTimeout(timer);
  clearTimeout(tuneTimer);
  moving = '';
  settle();
}
function letGo(src) {
  for (const [act, by] of held) if (!src || by.has(src)) for (const s of [...by]) if (!src || s === src) release(act, s);
}
function direct(dir, src, t0) {
  stopMoving();
  moving = dir;
  if (!isOpen() && !modal() && (dir === 'left' || dir === 'right')) {
    if (src === 'stick') return; // too easily pushed
    say(dir === 'left' ? 'Hold for the channel before' : 'Hold for the next channel', 900);
    tuneTimer = setTimeout(() => { if (moving === dir && !document.hidden) step(dir === 'right' ? 1 : -1); }, TUNE_HOLD);
    return;
  }
  go(dir);
  const again = () => {
    if (moving !== dir || now() - t0 > REPEAT_MAX) return;
    usedAt = now();
    go(dir);
    timer = setTimeout(again, REPEAT_EVERY);
  };
  timer = setTimeout(again, REPEAT_AFTER);
}
function go(dir) {
  if (!isOpen() && !modal() && (dir === 'left' || dir === 'right')) return;
  if (!ring || !cur || !inScope(cur)) { // the first press only shows where one is
    const e = (cur && !cur.isConnected && at && !modal() ? nearest(targets(), at) : null) ?? start();
    if (e) place(e);
    return;
  }
  if ((dir === 'left' || dir === 'right') && isRange(cur)) return slide(cur, dir);
  move(dir);
}

// ---------------------------------------------------------------- keyboard
const typing = (e) => e?.matches?.('textarea, select, [contenteditable], input:not([type=range], [type=checkbox], [type=radio], [type=button])');
addEventListener('keydown', (e) => {
  if (e.ctrlKey || e.altKey || e.metaKey) return;
  if (e.key === 'Tab') { // in the order of the page, kept inside a dialog
    if (!isOpen() && !modal()) return;
    e.preventDefault();
    usedAt = now();
    const l = targets(), i = l.indexOf(ring ? cur : document.activeElement);
    if (l.length) place(l[(i + (e.shiftKey ? -1 : 1) + l.length) % l.length]);
    return;
  }
  const act = KEYS[e.key];
  if (!act || (typing(e.target) && act !== 'escape')) return;
  e.preventDefault();
  e.stopImmediatePropagation();
  if (!e.repeat) press(act, 'key');
}, true);
addEventListener('keyup', (e) => { if (KEYS[e.key]) release(KEYS[e.key], 'key'); }, true);
addEventListener('pointerdown', (e) => { if (e.isTrusted) { stopMoving(); unring(); } }, true);

// ---------------------------------------------------------------- gamepads
let polling = false;
const pads = new Map();        // index -> { id, map, down, stick, armed, since }
let mouseAt = -1e9, mx = 0, my = 0; // when the mouse last moved: L4T moves it with the left stick
addEventListener('pointermove', (e) => {
  if (e.pointerType !== 'mouse' || (e.screenX === mx && e.screenY === my)) return;
  mx = e.screenX;
  my = e.screenY;
  mouseAt = now();
}, { capture: true, passive: true });

const connected = () => { try { return [...navigator.getGamepads()].filter((p) => p?.connected && p.buttons.length >= 4); } catch { return []; } };
function mapFor(p) {
  const nintendo = /057e|nintendo|joy-?con/i.test(p.id);
  const map = { ...(p.mapping === 'standard' ? (nintendo ? NINTENDO_STANDARD : STANDARD) : nintendo ? NINTENDO_RAW : OTHER_RAW) };
  try {
    for (const [k, v] of Object.entries(JSON.parse(stored('swrx-pad') || '{}')))
      if (k === '*' || p.id.toLowerCase().includes(k.toLowerCase())) Object.assign(map, v);
  } catch { console.warn('pad.js: swrx-pad in localStorage is not valid JSON'); }
  return map;
}
/** The left stick as a direction. It counts only after it has been seen at rest, and not once it has hung on one side. */
function stick(p, k) {
  const x = p.axes[0] ?? 0, y = p.axes[1] ?? 0, far = Math.max(Math.abs(x), Math.abs(y)), t = now();
  if (far < STICK_OFF) { k.armed = true; return ''; }
  if (!k.armed || k.map.stick === false) return '';
  if (k.stick) {
    if (t - k.since > STICK_STUCK) { k.armed = false; return ''; }
    return k.stick;
  }
  if (far < STICK_ON) return '';
  if (t - mouseAt < 300) { k.armed = false; return ''; } // this push moves the mouse
  k.since = t;
  return Math.abs(x) > Math.abs(y) ? (x > 0 ? 'right' : 'left') : (y > 0 ? 'down' : 'up');
}
function read(p) {
  let k = pads.get(p.index);
  const first = !k || k.id !== p.id;
  if (first) pads.set(p.index, k = { id: p.id, map: mapFor(p), down: new Set(), dead: new Set(), raw: new Set(), stick: '', armed: false, since: 0 });
  const on = new Set(), debug = first || k.debug ? stored('swrx-pad-debug') === '1' : false;
  k.debug = debug;
  for (const act of Object.keys(STANDARD)) if ([k.map[act]].flat().some((b) => b != null && p.buttons[b]?.pressed)) on.add(act);
  const hat = k.map.hat;
  if (hat != null && p.axes.length > hat + 1) {
    const [x, y] = [p.axes[hat], p.axes[hat + 1]];
    if (Math.abs(x) > 0.5) on.add(x > 0 ? 'right' : 'left');
    if (Math.abs(y) > 0.5) on.add(y > 0 ? 'down' : 'up');
  }
  if (debug) p.buttons.forEach((b, i) => { if (b.pressed && !k.raw.has(i)) { k.raw.add(i); say(`button ${i}  ·  ${p.mapping || 'no mapping'}  ·  ${p.id}`, 4000); } else if (!b.pressed) k.raw.delete(i); });
  if (first) k.dead = new Set(on); // already down when the pad was found: not meant for this page
  for (const act of k.dead) if (on.has(act)) on.delete(act); else k.dead.delete(act);
  const src = `pad${p.index}`;
  for (const act of k.down) if (!on.has(act)) release(act, src);
  for (const act of on) if (!k.down.has(act)) press(act, src);
  k.down = on;
  const dir = stick(p, k);
  if (dir !== k.stick) {
    if (k.stick) release(k.stick, 'stick');
    k.stick = dir;
    if (dir) press(dir, 'stick');
  }
}
/** About 30 times a second while there is a gamepad, and not at all otherwise. */
function poll() {
  const list = connected();
  for (const i of [...pads.keys()]) if (!list.some((p) => p.index === i)) { letGo(`pad${i}`); if (pads.get(i).stick) letGo('stick'); pads.delete(i); }
  if (!list.length) { polling = false; return; }
  if (document.hasFocus()) list.forEach(read);
  setTimeout(() => requestAnimationFrame(poll), 25); // hidden: no animation frames, so no polling either
}
function wake() {
  if (polling || !connected().length) return;
  polling = true;
  poll();
}
addEventListener('gamepadconnected', wake);
addEventListener('gamepaddisconnected', wake);
const forget = () => { letGo(); for (const k of pads.values()) { k.dead = new Set([...k.dead, ...k.down]); k.down = new Set(); k.stick = ''; k.armed = false; } };
addEventListener('blur', forget);
document.addEventListener('visibilitychange', () => { if (document.hidden) forget(); });
wake();
