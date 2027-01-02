#!/usr/bin/env python3
"""e40.py: one long recording without a break (firmware op 17), read out of the 4 MB behind the writer. Receive only. Run as root on the Switch,
with the phase 8 image that has op 17 freshly loaded, NetworkManager kept off the chip, swrx stopped.
  sudo python3 e40.py --limit 78 --ms 1000 --mhz 5658 --ant 1 --gains 5,0,3,1,3,0,0 --out /dev/shm/s1
Writes OUT.frames: frame n at byte 128 n, 30 samples (I, Q int16) in its first 120 bytes, sample 0 is the first of frame 2; of the first sample of each
frame bits 8-11 of Q are lost. And OUT.json: end, rate and `starts`, the recorder's starts as [number of the start, first new sample, sample it had
stopped at before, timer us]. Samples from a stop (after a stall already from 3 before it) to the next start are not valid.
Exit codes: 0 good, 1 no stream but the chip is well (quiet is given back), 3 the chip is stuck: restart the Switch.
Nothing here needs numpy. All chip addresses are those of struct work in phase8.c (static asserts there)."""
import argparse, ctypes, json, mmap, os, socket, struct, sys, threading, time

WORK = 0x2110A0
REPLY, LIVE, STARTS = WORK + 1628, WORK + 1876, WORK + 1024 + 128       # reply of 59 words; samples, frames out, halt; 16 x 3 words
PAGE = 0x211000
NB = 32768                                      # frames in the 4 MB
MARK, MARK_WORD = 0x5A17C0DE, 20                # as swrx: in every 64th frame; no sample looks like that. Gone once the frame is there
FLOOR = 0x5000 + 128 * 104
W = lambda b: 0x5000 + 128 * b
u32 = lambda v: v & 0xFFFFFFFF
s32 = lambda v: v - (1 << 32) if v >> 31 else v


class Dev:
    """The real chip: commands, its RAM through PCI BAR 2, the DMA buffer."""
    def __init__(self, ifname):
        here = os.path.dirname(os.path.abspath(__file__)); user = os.path.expanduser('~' + os.getenv('SUDO_USER', ''))
        for d in (here, here + '/../../tools', here + '/../tools', user + '/switch-analog-fpv/tools'):
            if os.path.exists(d + '/fpv_ioctl.py'): sys.path.insert(0, d); break
        import fpv_ioctl as F
        self.F, self.nl, self.idx = F, F.Nl(), socket.if_nametoindex(ifname)
        f = os.open('/dev/swdma', os.O_RDWR); self.bus = int(os.read(f, 48).split()[0], 16); self.m = mmap.mmap(f, 4 << 20)
        self.mem = ctypes.addressof(ctypes.c_char.from_buffer(self.m))
        f = os.open('/sys/class/net/%s/device/resource2' % ifname, os.O_RDWR | os.O_SYNC)
        self.r = mmap.mmap(f, 4096, offset=PAGE); self.ram = (ctypes.c_uint32 * 1024).from_buffer(self.r)     # one aligned 32-bit access each

    def io(self, cmd, data, n):
        try: return self.F.vendor_parse(self.nl.req(103, self.F.vendor_body(self.idx, cmd, data, n)))
        except OSError as e: raise Stuck('the driver says: %r' % e)


GAIN_MAX = (7, 7, 15, 7, 7, 15, 1)               # gains_ok() in phase8.c


class Stuck(Exception): pass


class Chip:
    def __init__(self, dev, a):
        self.d, self.a, self.R, self.v, self.lap, self.tsf = dev, a, 0, None, 0, 0
        self.key = 0x35565046

    def cmd(self, op, total, hint, runs=(), rnd=0, cfg=None, **p):
        """p: n, step, shift, timeout: what op 17 takes."""
        self.R = self.R + 1 & 255; a = self.a; g = a.gains
        q = struct.pack('<8I', self.key, op, total, self.d.bus, hint, self.R | rnd | (0 if cfg is None else 1 << 24 | cfg << 16), 0, FLOOR)
        q += struct.pack('<3I7H14sI', self.key, 0, 0, p.get('timeout', 400), a.ant | (0x200 | int(a.width[0]) | int(a.width[1]) << 3 | int(a.width[2]) << 6) << 4 if a.width else a.ant, 0x40, 1, 0, 0, 2 if g else 1, bytes(g or b''), 0)
        q += struct.pack('<HBBI4B', p.get('n', 0), p.get('step', 3), p.get('shift', 4), 0, 1, 0, 4, a.limit) + struct.pack('<I', len(runs)) + b''.join(struct.pack('<2I', *r) for r in runs)
        r = self.d.io(0x719, q.ljust(140, b'\0'), 256); x = struct.unpack_from('<27I', r)
        if x[0] != self.key: raise Stuck('no answer of ours')
        if x[1] == 0:
            self.tsf = x[26]
            if x[2] >= 2 and not x[3]: raise Stuck('frames left behind: %s' % (x,))
        return x, r[108:]

    def simple(self, op): return struct.unpack_from('<4I', self.d.io(0x719, struct.pack('<2I', self.key, op).ljust(140, b'\0'), 256))

    def quiet(self, on):
        for _ in range(40):
            if self.simple(13 if on else 12)[1] == 0: return True
            time.sleep(.005)
        return False

    def loaded(self):
        try: ok = self.d.io(0x710, b'\0' * 4, 4)[:4] == b'FPV3'
        except Stuck as e:                      # stock firmware answers with an error of its own; 5 is the driver's timeout
            if getattr(e.__cause__, 'errno', None) in (None, 5): raise
            ok = False
        if not ok: sys.exit('the FPV firmware is not loaded, or not root')

    def setup(self):
        io, z = self.d.io, b'\0' * 4
        io(2, z, 4); io(263, b'mpc\0' + z, 8); io(86, z, 4); time.sleep(self.a.settle)     # its once-a-second round ends the power-up
        self.tune()

    def tune(self):
        t = struct.unpack_from('<I', self.d.io(0x718, struct.pack('<IHH', self.key, self.a.mhz, 0), 36), 4)[0]
        if t: sys.exit('tuning refused, status %d' % t)
        if not self.quiet(True): sys.exit('quiet refused')      # tuning ends the quiet, so after it

    def learn(self):
        """The order of the packet buffers, as Chip::map_buffers."""
        for _ in range(5):
            buf = self.round()
            if buf: break
        else: sys.exit('the order of the packet buffers does not add up')
        lap = len(buf); at = self.at
        runs, s = [], next((i for i in range(lap) if buf[i] != buf[i - 1] + 1), 0)
        for i in range(lap):
            q = buf[(s + i) % lap]
            if runs and runs[-1][1] + 1 == q: runs[-1][1] = q
            else: runs.append([q, q])
        self.buf, self.runs, self.lap, self.v = buf, runs, lap, (at + 60 * 125 + 7 + 35) % (lap * 128)
        print('packet buffers: round of %d, runs %s' % (lap, runs), flush=True)
        if len(runs) > 5: sys.exit('%d runs, the firmware takes 5: NetworkManager was on the chip? Load the firmware again with it kept off' % len(runs))

    def round(self):
        """The buffers of one round, or None if they are not certain: the recorder writes wherever the runs say."""
        o, at, lap = [], -1, 0
        for _ in range(60):
            x, t = self.cmd(11, 128, 1, rnd=0x200); b = struct.unpack_from('<64H', t); word = x[7]
            if x[1]: sys.exit('mapping refused, status %d' % x[1])
            if x[2] < 2 or not word: o, at = [], -1; continue
            at = word % 128 if at < 0 else at + 60 * 125 + 42
            if at % 128 != word % 128: o, at = [], word % 128
            for k in range(60):
                p = at // 128 + k; o += [0] * (p + 1 - len(o))
                if b[k]:
                    if o[p] and o[p] != b[k]: o, at = [], -1; break
                    o[p] = b[k]
            if at < 0: continue
            lap = next((p for p in range(300, len(o) - 48) if all(not o[4 + k] or not o[p + 4 + k] or o[4 + k] == o[p + 4 + k] for k in range(40))), 0)
            if lap and len(o) >= 2 * lap - 60: break
        if not lap: sys.exit('no order in the packet memory')
        buf = [0] * lap
        for i, q in enumerate(o):
            if q: buf[i % lap] = q
        # One that was never seen is filled in only where its neighbours leave no doubt, so never behind a jump.
        for i in range(lap):
            if buf[i]: continue
            a = next(k for k in range(1, lap) if buf[i - k]); b = next(k for k in range(1, lap) if buf[(i + k) % lap])
            if buf[(i + b) % lap] - buf[i - a] != a + b: return None
            buf[i] = buf[i - a] + a
        self.at = at
        return buf if all(104 <= b <= 735 for b in buf) and len(set(buf)) == lap else None

    def place(self):
        """Where the next stream will lie, and its runs; passes frames through until at least 2100 words of a run are left."""
        while True:
            if self.v is None: self.learn()
            w = W(self.buf[self.v // 128]) + self.v % 128; k = next(i for i, q in enumerate(self.runs) if W(q[0]) <= w < W(q[1] + 1))
            if W(self.runs[k][1] + 1) - w >= 2100: return w, [(W(a), (b - a + 1) * 128) for a, b in self.runs[k:] + self.runs[:k]]
            x, _ = self.cmd(11, 128, 1)
            if x[1]: sys.exit('pass refused, status %d' % x[1])
            self.v = (self.v + 60 * 125 + 7 + 35) % (self.lap * 128) if x[2] >= 2 else None


class Follower(threading.Thread):
    """Copies frames out behind the writer. Two witnesses: the firmware's count of frames gone out, and the marks in the memory itself."""
    def __init__(self, dev, total, last_tsf, out, a):
        super().__init__(daemon=True)
        self.d, self.total, self.last, self.out, self.a = dev, total, last_tsf, out, a
        self.pos, self.starts, self.nstart, self.missed, self.lost = 2, [], 0, 0, []
        self.over = self.behind = self.waited = self.unmarked = self.copy_s = self.lead = 0; self.gap = 0.; self.began = None; self.ended = None; self.err = None; self.prio = False
        self.m32 = (ctypes.c_uint32 * (1 << 20)).from_address(dev.mem)
        for f in range(8, NB, 64): self.m32[32 * f + MARK_WORD] = MARK

    def r(self, addr): return self.d.ram[(addr - PAGE) >> 2]

    def take_starts(self):
        n = self.r(REPLY + 84)
        if n == 0xFFFFFFFF: raise Stuck('the chip reads as all ones')
        if n > self.nstart + 15: self.missed += n - 15 - self.nstart; self.nstart = n - 15
        got = [(k, tuple(self.r(STARTS + 12 * (k & 15) + 4 * i) for i in range(3))) for k in range(self.nstart, n)]
        now = self.r(REPLY + 84)                # entries that were written over meanwhile do not count
        for k, e in got:
            if now - k > 15: self.missed += 1
            else: self.starts.append((k,) + e)
        self.nstart = n

    def copy(self, to):
        """Frames pos .. to - 1. False: the writer came round."""
        a = self.pos; t = time.perf_counter()
        while a < to:
            s = a % NB; n = min(to - a, NB - s, 1024)
            ctypes.memmove(self.out + 128 * a, self.d.mem + 128 * s, 128 * n); a += n
        self.copy_s += time.perf_counter() - t
        gone = self.gone() if self.ended is None else self.ended
        self.behind = max(self.behind, gone - self.pos)
        if gone - self.pos > NB - 256: return False
        for f in range((self.pos + 55) // 64 * 64 + 8, to, 64): self.m32[32 * (f % NB) + MARK_WORD] = MARK         # for the next time round
        self.pos = to; return True

    def gone(self): return self.r(LIVE + 4)

    def overrun(self, gone):
        """Too late: go on in the middle of what is there; what was skipped is lost."""
        self.over += 1; to = gone - NB // 2; self.lost.append((self.pos, to)); self.pos = to
        # The marks between writer and reader are gone: set them where the writer surely is not yet; before that only the count tells.
        self.unmarked = gone + 4096
        for f in range((self.unmarked + 55) // 64 * 64 + 8, to + NB, 64): self.m32[32 * (f % NB) + MARK_WORD] = MARK

    def arrived(self, gone):
        """The frame up to which (exclusive) everything is in the memory."""
        top = min(gone - 2, self.total - 1)     # the last one counted may still be on its way
        f = (self.pos + 55) // 64 * 64 + 8      # first mark at or after pos
        if f < 8: f = 8
        ok = self.pos
        while f <= top:
            if f >= self.unmarked and self.m32[32 * (f % NB) + MARK_WORD] == MARK: self.waited += 1; return ok
            ok = f; f += 64
        return ok

    def run(self):
        try:
            try: os.sched_setscheduler(0, os.SCHED_FIFO, os.sched_param(4)); self.prio = True
            except OSError: pass
            while self.ended is None:           # a new command: another timer value, stage 4
                tsf = self.r(REPLY + 104)
                if tsf and tsf != self.last and tsf != 0xFFFFFFFF and self.r(REPLY + 8) == 4: break
                time.sleep(.0002)
            self.began = tb = time.perf_counter(); halted = False
            while self.ended is None:
                t = time.perf_counter(); self.gap = max(self.gap, t - tb); tb = t
                if self.a.stop_ms and not halted and t - self.began > self.a.stop_ms / 1e3: self.d.ram[(LIVE + 8 - PAGE) >> 2] = 1; halted = True
                if self.a.sleep_at and t - self.began > self.a.sleep_at / 1e3: self.a.sleep_at = 0; time.sleep(self.a.sleep_ms / 1e3)
                self.take_starts(); gone = self.gone()
                if gone - self.pos > NB - 256: self.overrun(gone); continue
                to = self.arrived(gone)
                if to > self.pos:
                    if not self.copy(to): self.overrun(self.gone())
                else: time.sleep(.00025)
        except Exception as e: self.err = e

    def finish(self, frames):
        """After the command: what is left. The memory keeps still now."""
        self.ended = frames; self.join()
        if self.err: raise self.err
        self.take_starts(); last = frames - 1   # the last frame is a short one without samples
        if last - self.pos > NB - 256: self.overrun(last)
        if last > self.pos and not self.copy(last): raise Stuck('cannot be')


def room(path, size):
    f = os.open(path + '.frames', os.O_RDWR | os.O_CREAT | os.O_TRUNC, 0o600)
    try: os.posix_fallocate(f, 0, size); return mmap.mmap(f, size, mmap.MAP_SHARED | getattr(mmap, 'MAP_POPULATE', 0))
    finally: os.close(f)


def one(c, a, total, path):
    """One stream. Returns its figures, or None if the rate was not taken or the place was lost: ask again."""
    w, runs = c.place(); d = c.d; size = 128 * total; o = room(path, size); view = ctypes.c_char.from_buffer(o)
    fo = Follower(d, total, c.tsf, ctypes.addressof(view), a); fo.start(); t0 = time.perf_counter()
    frames = total
    try:
        x, t = c.cmd(17, total, w, runs, cfg=2 | 1 << 3, n=a.limit_ms, step=a.threshold, shift=a.batch << 1 | (not a.no_overlap), timeout=a.window)
        call = time.perf_counter() - t0; ev = struct.unpack_from('<32I', t); frames = ev[31] or total
        if x[1]: fo.ended = 2; fo.join(); sys.exit('refused, status %d%s' % (x[1], ': this image has no op 17?' if x[1] == 2 else ''))
        if x[2] < 2: c.v = None; fo.ended = 2; fo.join(); print('something was under way, not started'); return None
        if not x[25] >> 16: fo.ended = 2; fo.join(); print('the chip started its radio again: tuning anew'); c.tune(); c.v = None; return None
        if x[7] != w: c.v = None; fo.ended = 2; fo.join(); print('the frames lay elsewhere (%x, not %x): learning the order anew' % (x[7], w)); return None
        if not x[21]: fo.ended = 2; fo.join(); sys.exit('nothing was recorded: the firmware refused the request, status %d; its frames were passed through' % x[24])
        fo.finish(frames)
    finally:
        if fo.ended is None: fo.ended = 2; fo.join()
    c.v = (c.v + 30 * (frames - 3) + 7 + 35) % (c.lap * 128)
    ratio = (x[20] >> 16) / 16384; fs = 40 * ratio * 32 / a.limit * (1 + a.ppm * 1e-6) if ratio else 0
    if ev[31] and not ev[30]: print('the chip did not take the rate: given up after %d frames' % frames); return None
    end = max(0, x[6] - (3 if ev[31] else 0)); st = fo.starts
    res = dict(frames=frames, samples=end, rate=fs, limit=a.limit, mhz=a.mhz, ant=a.ant, gains=a.gains, ended={0: 'all', 1: 'stop flag', 2: 'time'}[ev[30]], stalls=x[10], least_lead=s32(x[11]), starts=[list(e) for e in st], starts_keys=['number', 'first', 'stopped_at', 'timer_us'],
               starts_missed=fo.missed, lost_frames=[list(l) for l in fo.lost], call_ms=call * 1e3, timer0=x[26])
    json.dump(res, open(path + '.json', 'w'))
    # what the recorder lost at each start: its time minus the samples in between
    gaps = [u32(b[3] - p[3]) - (b[2] - p[1]) / fs for p, b in zip(st, st[1:]) if b[0] == p[0] + 1] if fs else []
    gs = sorted(gaps); span = sum(gaps) + end / fs if fs else 0
    # is what came what the chip sends? No mark left; the top four bits of I and Q repeat the sign (not in a frame's first sample)
    left = bad = seen = 0; lost = lambda f: any(p <= f < q for p, q in fo.lost); w32 = (ctypes.c_uint32 * (size // 4)).from_buffer(o)
    for f in range(8, frames - 1, 64):
        if lost(f): continue
        left += w32[32 * f + MARK_WORD] == MARK
        for k in (1, 15, 29):
            v = w32[32 * f + k]; seen += 1; bad += any((h >> 11 & 31) not in (0, 31) for h in (v & 0xFFFF, v >> 16))
    del w32, view
    print('%s: %d samples in %.1f ms, %.4f MS/s nominal | ended by %s | starts %d (missed %d), us lost at each: median %.1f most %.1f | stalls %d, least lead %d' % (path, end, span / 1e3, fs, res['ended'], x[21], fo.missed, gs[len(gs) // 2] if gs else 0, gs[-1] if gs else 0, x[10], s32(x[11])))
    print('   host: overruns %d (%d frames lost), furthest behind %d of %d frames, longest pass %.1f ms, copying %.0f MB/s, %.0f %% of the time, real-time %s, waits at a mark %d | marks left %d, odd samples %d of %d | call %.1f ms, on the chip %.1f ms' % (
        fo.over, sum(q - p for p, q in fo.lost), fo.behind, NB, fo.gap * 1e3, 128e-6 * frames / max(fo.copy_s, 1e-9), 100 * fo.copy_s / call, 'yes' if fo.prio else 'NO', fo.waited, left, bad, seen, call * 1e3, x[19] / 1e3), flush=True)
    if s32(x[11]) < 100: print('   least lead %d: the recorder came too close to the frames being made, some samples near stalls may be wrong' % s32(x[11]))
    res.update(left=left, odd=bad, over=fo.over); return res


def main(argv=None, dev=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter); A = p.add_argument
    A('--limit', type=int, default=78, help='rate = 40 x 1.5025 x 32 / limit MS/s (default 78: 24.66)'); A('--ms', type=float, default=1000); A('--frames', type=int, default=0, help='instead of --ms'); A('--n', type=int, default=1, help='streams, one after the other')
    A('--ant', type=int, default=1, choices=(0, 1)); A('--width', default='', help='the receive filter, 110 as for 40 MHz (notes/14), which the receiver uses; without: as the firmware has it'); A('--gains', default='', help='7 or 14 numbers; without: as the firmware has them'); A('--mhz', type=int, default=5658); A('--ppm', type=float, default=520, help='how much faster the chip samples than it says (520 measured at 5658)')
    A('--batch', type=int, default=8); A('--no-overlap', action='store_true', help='do not make a frame while the recorder is looked after'); A('--window', type=int, default=350, help='320-500: words before the end of a run from which on the recorder is waited for; it decides how much a start loses. The recorder is stopped within 8 x (this - 225) words of the frames being made'); A('--threshold', type=int, default=30, help='words a us above which the rate was not taken')
    A('--limit-ms', type=int, default=0, help='the firmware ends by itself then; default: what it needs + 100'); A('--stop-ms', type=float, default=0, help='set the stop flag after so long'); A('--sleep-at', type=float, default=0, help='test: the reader sleeps, from this ms on'); A('--sleep-ms', type=float, default=60)
    A('--out', default='/dev/shm/e40'); A('--if', dest='ifname', default='wlp1s0'); A('--settle', type=float, default=2.2)
    a = p.parse_args(argv)
    if a.width and (len(a.width) != 3 or set(a.width) - set('01234567')): p.error('--width: three digits 0-7')
    a.gains = [int(v) for v in a.gains.split(',')] if a.gains else None
    if a.gains and len(a.gains) == 7: a.gains *= 2
    if a.gains and len(a.gains) != 14: p.error('7 or 14 gains')
    if a.gains and any(not 0 <= g <= GAIN_MAX[i % 7] for i, g in enumerate(a.gains)): p.error('gains go up to %s' % (GAIN_MAX,))
    if not 48 < a.limit <= 95: p.error('--limit 49-95')
    if not 1 <= a.batch <= 31 or not 320 <= a.window <= 500: p.error('--batch 1-31, --window 320-500')
    if not 1 <= a.threshold <= 255: p.error('--threshold 1-255')
    fs = 40 * 1.5025 * 32 / a.limit; total = a.frames or int(a.ms * 1e3 * fs / 30) + 3; total = max(128, total + 127 & ~127); need = total * 30 / fs / 1e3
    if total > 1 << 22: p.error('at most %d frames' % (1 << 22))
    a.limit_ms = a.limit_ms or min(int(need) + 100, 1800)
    # The driver waits 2 s for a command and then counts the chip as dead. Before the recorder starts up to 83 ms may go by (the MAC), after it 5 ms and the reply.
    if not 1 <= a.limit_ms <= 1800: p.error('--limit-ms 1-1800: the driver gives up at 2000')
    if need > a.limit_ms: print('note: %d frames need %.0f ms, the firmware will end after %d' % (total, need, a.limit_ms))
    names = [a.out + ('-%d' % k if a.n > 1 else '') for k in range(a.n)]
    try:                                        # the files before the chip: 105 MB a second of stream
        v = os.statvfs(os.path.dirname(a.out) or '.')
        if v.f_bavail * v.f_frsize < a.n * 128 * total: raise OSError(28, 'only %d MB free' % (v.f_bavail * v.f_frsize >> 20))
        for k in names: room(k, 128 * total).close()
    except OSError as e: p.exit(1, 'no room for %d x %d MB at %s: %s. The chip was not asked for anything.\n' % (a.n, 128 * total >> 20, a.out, e))
    stop = lambda e: (print('STOP: %s. Ask nothing more of the chip and do NOT reload the driver: restart the Switch.' % e), sys.exit(3))
    out = []; stuck = False
    try: c = Chip(dev or Dev(a.ifname), a); c.loaded()
    except Stuck as e: stop(e)
    try:
        c.setup(); tries = 0
        while len(out) < a.n:
            r = one(c, a, total, names[len(out)])
            if r: out.append(r); tries = 0
            else:
                tries += 1
                if tries > 8: sys.exit('no stream in 8 tries')
    except Stuck as e:
        stuck = True; stop(e)
    finally:                                    # whatever went wrong here in the program: let the chip hear packets again
        if not stuck:
            try:
                if not c.quiet(False): print('the chip did not end its quiet: it hears no packets until the next tuning or op 12')
            except Stuck as e: stop(e)
    return out


if __name__ == '__main__': main()
