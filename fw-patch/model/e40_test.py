#!/usr/bin/env python3
"""tools/e40.py against a stand-in for the chip in this process: same requests, replies, live words and marks, full rate. Needs numpy."""
import contextlib, ctypes, io, json, os, struct, sys, tempfile, time
import numpy as np
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '../tools'))
import e40
K = 0x35565046


class Fake:
    bus = 0xFF400000
    def __init__(s, runs=((140, 735), (104, 106), (112, 117)), fast=(), moved=(), radio=(), stall_at=None, scale=1.0, dead=False, unseen=(), unseen_once=(), refused=False, io_error=0, stock=False):
        s.runs = runs; s.buf = [b for a, z in runs for b in range(a, z + 1)]; s.lap = len(s.buf); s.V = 777; s.t = 5_000_000; s.n17 = 0; s.held = False; s.tuned = 0
        s._m = ctypes.create_string_buffer(4 << 20); s.mem = ctypes.addressof(s._m); s.m = np.frombuffer(s._m, '<u4').reshape(-1, 32); s.ram = (ctypes.c_uint32 * 1024)()
        s.fast, s.moved, s.radio, s.stall_at, s.scale, s.dead = fast, moved, radio, stall_at, scale, dead; s.faults = []
        s.unseen, s.once, s.refused, s.io_error, s.stock = unseen, list(unseen_once), refused, io_error, stock; s.asked = 0; s.maps = 0
        s.setr(e40.LIVE + 8, 1)           # left over from before
    def setr(s, a, v): s.ram[a - e40.PAGE >> 2] = v & 0xFFFFFFFF
    def phys(s, v): v %= s.lap * 128; return 0x5000 + 128 * s.buf[v // 128] + v % 128
    @staticmethod
    def sample(n, v=0):                          # what sample n looks like: 11 + 11 bits of its number, as 12-bit I and Q with the sign repeated
        i, q = (n & 0xFFF).astype(np.int64), (n >> 12 & 0xFFF).astype(np.int64); i = np.where(i > 2047, i - 4096, i) & 0xFFFF; q = np.where(q > 2047, q - 4096, q) & 0xFFFF
        return (i | q << 16).astype(np.uint32)
    def io(s, cmd, d, n):
        s.asked += 1
        if s.stock or s.io_error and cmd == 0x719 and s.asked > s.io_error:
            try: raise OSError(23 if s.stock else 5, 'driver')
            except OSError as e: raise e40.Stuck('the driver says: %r' % e) from e
        if cmd == 0x710: return b'FPV3'
        if cmd == 0x718: s.held = False; s.tuned = struct.unpack_from('<H', d, 4)[0]; return bytes(36)
        if cmd != 0x719: return bytes(n)
        q = struct.unpack('<35I', d); op = q[1]; x = [0] * 27; x[0] = K; tail = bytearray(128)
        if op in (12, 13): s.held = op == 13; return struct.pack('<4I', K, 0, 0, s.held) + bytes(240)
        if not s.held: s.faults.append('not quiet')
        for a in range(e40.REPLY, e40.REPLY + 236, 4): s.setr(a, 0)
        for k in range(3): s.setr(e40.LIVE + 4 * k, 0)
        s.t += 3000; x[26] = s.t; s.setr(e40.REPLY + 104, s.t); x[2], x[3], x[25] = 4, 1, 1 << 16
        if op == 11:
            x[7] = s.phys(s.V)
            if q[5] & 0x200:
                s.maps += 1; hide = s.unseen + tuple(s.once if s.maps <= 24 else ())       # 24: more than one learning takes
                struct.pack_into('<59H', tail, 0, *[0 if b in hide else b for b in (s.buf[(s.V // 128 + k) % s.lap] for k in range(59))])
            s.m[:1024] = 0x1234; s.V += 60 * 125 + 42; return struct.pack('<27I', *x) + tail + bytes(20)
        lim, step, shift = struct.unpack_from('<HBB', d, 76); ant, limit = struct.unpack_from('<H', d, 46)[0], d[87]; total = q[2]; run = struct.unpack_from('<%dI' % (2 * q[22]), d, 92)
        want = s.phys(s.V); k = next(i for i, r in enumerate(s.runs) if 0x5000 + 128 * r[0] <= want < 0x5000 + 128 * (r[1] + 1)); exp = [v for a, b in s.runs[k:] + s.runs[:k] for v in (0x5000 + 128 * a, 128 * (b - a + 1))]
        if s.n17 in s.moved: s.V += 1000; want = s.phys(s.V)
        elif q[4] != want or list(run) != exp: s.faults.append('wrong place or runs %x %x %s %s' % (q[4], want, run, exp))
        me = s.n17; s.n17 += 1; x[7] = want; x[20] = 166 | int(1.5025 * 16384) << 16; ev = [0] * 32; fs = 40 * 1.5025 * 32 / limit * 1.00052 * s.scale
        if me in s.moved: s.V += 60 * 125 + 42; return struct.pack('<27I', *x) + tail + bytes(20)
        if me in s.radio: x[25] = 0; s.held = False; s.V += 7 * 500; return struct.pack('<27I', *x) + tail + bytes(20)
        if s.refused: x[24] = 2; return struct.pack('<27I', *x) + tail + bytes(20)
        if me in s.fast: ev[31] = 256; x[21] = 1; x[6] = 1600; s.V += 30 * 253 + 42; return struct.pack('<27I', *x) + struct.pack('<32I', *ev) + bytes(20)
        s.setr(e40.REPLY + 8, 4)
        # the recorder's stretches: to the end of each run; its last word is lost; 2 us until the next start
        st = []; pos = 0; left = 0x5000 + 128 * (s.runs[k][1] + 1) - want; t = 400.; i = k; endw = 30 * (total - 3) - 8
        while pos < endw: st.append([pos, (pos - 1) % (1 << 32) if pos else 0, t]); t += left / fs + 2; pos += left; i = (i + 1) % len(s.runs); left = 128 * (s.runs[i][1] - s.runs[i][0] + 1)
        late = 0
        if s.stall_at:
            for j, e in enumerate(st):
                if e[2] > s.stall_at: e[2] += 150; late = 1
                if e[2] > s.stall_at and late == 1 and not x[10]: x[10] = 1
        t0 = time.perf_counter(); f = 0; ns = 0; done = 0; end = total; why = 0; two = s.m
        while f < end - 1:
            us = (time.perf_counter() - t0) * 1e6
            while ns < len(st) and st[ns][2] <= us:
                e = st[ns]; b = e40.STARTS + 12 * (ns & 15); s.setr(b, e[0]); s.setr(b + 4, e[1]); s.setr(b + 8, s.t + int(e[2])); ns += 1; s.setr(e40.REPLY + 84, ns)
            e = st[max(ns - 1, 0)]; lim2 = st[ns][0] if ns < len(st) else endw; v = int(min(lim2, e[0] + max(0, us - e[2]) * fs)) if ns else 0
            g = (min(end - 1, v // 30 + 1) if v < endw else end - 1) if not why else end - 1
            while f < g:
                m = min(g - f, 32768 - f % 32768, 1024); w = np.arange(30 * (f - 2), 30 * (f - 2 + m)).reshape(m, 30); d2 = s.sample(w); d2[:, 0] &= 0xF0FFFFFF; r = f % 32768
                two[r:r + m, :30] = d2; f += m
            s.setr(e40.LIVE, v); s.setr(e40.LIVE + 4, f)
            if s.dead and us > 20000: x[3] = 0; x[6] = v; break
            if not why and (s.ram[e40.LIVE + 8 - e40.PAGE >> 2] or us > lim * 1000): why = 1 if s.ram[e40.LIVE + 8 - e40.PAGE >> 2] else 2; end = (f + 254) // 128 * 128; ev[30], ev[31] = why, end; x[6] = v
            time.sleep(.0001)
        if not why: x[6] = endw
        x[8] = x[9] = end; x[11] = 2900; x[21] = ns; x[19] = int((time.perf_counter() - t0) * 1e6); s.V += 30 * (end - 3) + 42; s.t += x[19]
        s.setr(e40.REPLY + 84, ns)
        return struct.pack('<27I', *x) + struct.pack('<32I', *ev) + bytes(20)


def check(name, args, want, exits=None, after=None, **kw):
    dev = Fake(**kw); buf = io.StringIO(); why = ''
    with tempfile.TemporaryDirectory(dir='/dev/shm') as t:
        try:
            with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(buf): r = e40.main((args if '--out' in args else args + ['--out', t + '/x']) + ['--settle', '0'], dev)
        except SystemExit as e: r = None; why = '' if exits is not None and (e.code == exits or isinstance(exits, str) and isinstance(e.code, str) and e.code.startswith(exits)) else 'exit %r' % (e.code,)
        if exits is None and r is not None:
            for i, x in enumerate(r):
                p = t + '/x' + ('-%d' % i if len(r) > 1 else ''); f = np.fromfile(p + '.frames', '<u4').reshape(-1, 32)[2:, :30]; j = json.load(open(p + '.json')); n = j['samples']; g = f.reshape(-1)[:n].copy()
                exp = Fake.sample(np.arange(n)); exp[::30] &= 0xF0FFFFFF; ok = g == exp
                for a, b in j['lost_frames']: ok[30 * (a - 2):30 * (b - 2)] = True
                if not ok.all(): why += ' %d samples wrong, first %d' % ((~ok).sum(), np.argmin(ok))
                if [e[0] for e in j['starts']] != list(range(len(j['starts']))) and not j['starts_missed']: why += ' starts not in order'
                if x['left'] or x['odd']: why += ' marks %d odd %d' % (x['left'], x['odd'])
            why += want(r) or ''
        elif exits is not None and r is not None: why = 'did not stop'
    if after: why += after(dev) or ''
    if dev.faults: why += ' ' + '; '.join(dev.faults[:2])
    print('%s  %s%s' % ('FAIL' if why else 'PASS', name, ': ' + why + '\n' + buf.getvalue() if why else '')); 
    if os.getenv('V'): print(buf.getvalue())
    return not why


over = lambda n: lambda r: '' if all((x['over'] > 0) == n for x in r) else ' overruns %s' % [x['over'] for x in r]
def ended(e, ms=None): return lambda r: '' if r[0]['ended'] == e and not r[0]['over'] and (ms is None or abs(r[0]['samples'] / r[0]['rate'] / 1e3 - ms) < 15) else ' ended by %s after %d samples' % (r[0]['ended'], r[0]['samples'])
untouched = lambda d: '' if not d.asked else ' the chip was asked %d times' % d.asked
loud = lambda d: ' left quiet' if d.held else ''
ok = [check('1 s, three streams', ['--ms', '1000', '--n', '3'], over(False)),
      check('one run of buffers', ['--ms', '300'], over(False), runs=((104, 707),)),
      check('rate not taken twice, then it is', ['--ms', '100', '--n', '2'], over(False), fast=(0, 1)),
      check('frames lie elsewhere: learnt anew', ['--ms', '100'], over(False), moved=(0,)),
      check('the radio started again: tuned anew', ['--ms', '100'], over(False), radio=(0,)),
      check('stop flag', ['--ms', '1000', '--stop-ms', '200'], ended('stop flag', 200)),
      check('time limit', ['--ms', '1000', '--limit-ms', '150'], ended('time', 150)),
      check('a stall is reported', ['--ms', '200'], lambda r: '' if r[0]['stalls'] else ' no stall', stall_at=90000),
      check('reader asleep for 60 ms: reported as lost, the rest right', ['--ms', '400', '--sleep-at', '100'], over(True)),
      check('reader asleep for 20 ms: nothing lost', ['--ms', '400', '--sleep-at', '100', '--sleep-ms', '20'], over(False)),
      check('the engine is stuck: stop at once', ['--ms', '100'], None, exits=3, dead=True),
      check('the driver times out: stop at once', ['--ms', '100'], None, exits=3, io_error=20, after=lambda d: '' if d.asked == 21 else ' asked again after it'),
      check('stock firmware: said so, no alarm', ['--ms', '100'], None, exits='the FPV firmware is not loaded', stock=True, after=lambda d: '' if d.asked == 1 else ' asked on'),
      check('gains too high refused before the chip is asked', ['--ms', '100', '--gains', '5,0,3,1,3,16,0'], None, exits=2, after=untouched),
      check('window out of range', ['--ms', '100', '--window', '1000'], None, exits=2, after=untouched),
      check('time limit too long', ['--ms', '100', '--limit-ms', '1900'], None, exits=2, after=untouched),
      check('no such folder: the chip is not asked', ['--ms', '20', '--out', '/nonexistent/x'], None, exits=1, after=untouched),
      check('no room: the chip is not asked', ['--ms', '1000', '--n', '100000'], None, exits=1, after=untouched),
      check('never takes the rate: quiet given back', ['--ms', '20'], None, exits='no stream in 8 tries', fast=range(99), after=loud),
      check('the recording refused: said so, quiet given back', ['--ms', '20'], None, exits='nothing was recorded', refused=True, after=loud),
      check('a buffer within a run never seen: filled in', ['--ms', '100'], over(False), unseen=(300,)),
      check('two in a row at the end of the memory never seen: refused', ['--ms', '100'], None, exits='the order of the packet buffers does not add up', unseen=(734, 735), after=loud),
      check('the first behind a jump never seen: refused, not filled in as 736', ['--ms', '100'], None, exits='the order of the packet buffers does not add up', unseen=(104,), after=loud),
      check('the same, seen later: learnt again', ['--ms', '100'], over(False), unseen_once=(112,)),
      check('5 runs', ['--ms', '100'], over(False), runs=tuple((104 + 120 * (4 - i), 104 + 120 * (4 - i) + 110) for i in range(5))),
      check('6 runs refused', ['--ms', '100'], None, exits='6 runs, the firmware takes 5', runs=tuple((104 + 100 * (5 - i), 104 + 100 * (5 - i) + 90) for i in range(6)), after=loud)]
print('%d of %d' % (sum(ok), len(ok))); sys.exit(not all(ok))
