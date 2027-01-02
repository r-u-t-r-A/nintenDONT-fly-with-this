#!/usr/bin/env python3
"""A stand-in for the Switch receiver: serves ../ui and speaks its WebSocket protocol with made-up pictures.
Standard library only.   python3 mock.py [--port 8088] [--state live]
States (also set while running: GET /mock?state=...): live, idle, starting, error, nosignal (no lock),
freeze (status goes on, no new frames), silent (nothing is sent). /mock?drop=1 closes every socket.
/mock alone answers with the commands received, as JSON."""
import argparse, base64, hashlib, json, math, os, random, struct, threading, time
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

UI = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'ui')
TABLE = {'A': [5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725], 'B': [5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866],
         'E': [5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945], 'F': [5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880],
         'R': [5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917], 'L': [5362, 5399, 5436, 5473, 5510, 5547, 5584, 5621]}
CHANNELS = [{'name': f'{b}{i + 1}', 'mhz': m, 'offset': 0, 'ok': 5645 <= m <= 5925} for b, l in TABLE.items() for i, m in enumerate(l)]
ON_AIR = [(5880, 45, 'NTSC'), (5843, 19, 'PAL')]
HD_AIR = [(5658, 18, 'HDZero')]
def on_air(): return HD_AIR if R.set['system'] == 'hdzero' else ON_AIR
STEPS = 12


class Radio:
    state, mode, watch, found, step = 'live', 'idle', 0, [], 0
    set = {'antenna': 'auto', 'colour': '1', 'comb': '1', 'smooth': '1', 'std': 'auto', 'osd': '1', 'system': 'analog'}
    commands, clients, scan_at = [], [], 0.0


R = Radio()
BASE = {}
ORIGIN = None  # --origin: one more page that may connect
EXITS = False  # --exits: "quit" ends the program, as it ends the receiver


def base_picture(colour, hd=False):
    """A plain scene, 720 x 480 (HDZero: 960 x 720), made once: sky, ground, a gate."""
    if (colour, hd) not in BASE:
        w, h, rows = (960, 720, []) if hd else (720, 480, [])
        for y in range(h):
            row = bytearray()
            for x in range(w):
                hill = 250 + 40 * math.sin(x / 90) + 15 * math.sin(x / 23)
                if y < hill: c = (90 + y // 4, 140 + y // 4, 215)
                else: c = (70 + (x ^ y) % 24, 120 + (y - 250) // 6, 60)
                d = math.hypot(x - 380, (y - 230) * 1.1)
                if 95 < d < 118: c = (235, 90, 40)
                if not colour: c = (int(.3 * c[0] + .59 * c[1] + .11 * c[2]),) * 3
                row += bytes((*c, 255))
            rows.append(row)
        BASE[colour, hd] = (w, h, b''.join(rows))
    return BASE[colour, hd]


def frame(n):
    w, h, px = base_picture(R.set['system'] == 'hdzero' or R.set['colour'] == '1', R.set['system'] == 'hdzero')
    px = bytearray(px)
    white = b'\xff' * (40 * 4)
    x = n * 12 % (w - 40)
    for y in range(40, 60): px[(y * w + x) * 4:(y * w + x + 40) * 4] = white
    for _ in range(3):  # pieces that did not arrive well
        y = random.randrange(h)
        px[y * w * 4:(y + 1) * w * 4] = bytes(b for v in random.randbytes(w) for b in (v, v, v, 255))
    return struct.pack('<IId', w, h, time.time() * 1000) + px


def spectrum(center):
    db = []
    for i in range(256):
        m = center - 20 + (i + .5) * 40 / 256
        v = -92 + random.gauss(0, 1.2)
        for f, snr, _ in on_air(): v = max(v, -92 + (snr + 6) * math.exp(-((m - f) / 5.5) ** 4) + random.gauss(0, 1.5))
        db.append(round(v, 1))
    return {'center_mhz': center, 'span_mhz': 40, 'db': db}


def status():
    if R.state == 'starting': return {'ev': 'status', 'mode': 'starting', 'text': 'Loading the radio firmware'}
    if R.state == 'error': return {'ev': 'status', 'mode': 'error', 'text': 'The Wi-Fi chip did not answer (mock)', 'set': R.set, 'channels': CHANNELS}
    if R.mode == 'scan':
        R.step = int((time.time() - R.scan_at) / .5)
        at = 5500 + R.step * 38
        for f, snr, std in on_air():
            if at > f and not any(x['mhz'] == f for x in R.found):
                R.found.append({'mhz': f, 'name': next(c['name'] for c in CHANNELS if c['mhz'] == f), 'snr': snr, 'std': std})
        if R.step >= STEPS:
            best = max(R.found, key=lambda f: f['snr'], default=None)
            R.mode, R.watch = ('watch', best['mhz']) if best else ('idle', 0)
        else:
            return {'ev': 'status', 'mode': 'scan', 'text': '', 'tuned_mhz': at, 'set': R.set, 'channels': CHANNELS, 'found': R.found,
                    'scan': {'step': R.step, 'steps': STEPS}, 'spectrum': spectrum(at)}
    s = {'ev': 'status', 'mode': R.mode, 'text': '', 'set': R.set, 'channels': CHANNELS, 'found': R.found}
    if R.mode == 'watch':
        air = next((a for a in on_air() if abs(a[0] - R.watch) < 4), None) if R.state != 'nosignal' else None
        s |= {'watch_mhz': R.watch, 'tuned_mhz': R.watch, 'antenna': 1 if R.set['antenna'] == '1' else 0, 'lock': bool(air), 'spectrum': spectrum(R.watch),
              'snr_db': round(air[1] + random.gauss(0, .4), 1) if air else 2.1, 'std': air[2] if air else None, 'colour': R.set['colour'] == '1',
              'pieces_s': 190.0, 'refresh_s': .03 if air else None, 'coverage': 1 if air else 0, 'fps': 60.0 if air else 0, 'lines_pct': 99.6 if air else 0}
    return s


class Handler(SimpleHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def __init__(self, *a): super().__init__(*a, directory=UI)
    def log_message(self, *a): pass

    def end_headers(self):
        self.send_header('Cache-Control', 'no-store')
        super().end_headers()

    def do_GET(self):
        u = urlparse(self.path)
        if u.path == '/ws': return self.socket()
        if u.path != '/mock': return super().do_GET()
        q = parse_qs(u.query)
        if 'state' in q: R.state = q['state'][0]
        if 'mode' in q: R.mode, R.watch, R.found = q['mode'][0], int(q.get('mhz', [0])[0]), []
        if 'drop' in q:
            for c in list(R.clients): c.shutdown(2)
        body = json.dumps({'state': R.state, 'mode': R.mode, 'watch': R.watch, 'commands': R.commands[-50:]}).encode()
        self.send_response(200)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    # ---- WebSocket
    def socket(self):
        org = self.headers.get('Origin')
        if org and org not in (f"http://{self.headers.get('Host')}", ORIGIN):  # as web.cpp
            self.close_connection = True
            return
        key = self.headers.get('Sec-WebSocket-Key', '')
        self.send_response(101)
        self.send_header('Upgrade', 'websocket')
        self.send_header('Connection', 'Upgrade')
        self.send_header('Sec-WebSocket-Accept', base64.b64encode(hashlib.sha1((key + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').encode()).digest()).decode())
        self.end_headers()
        self.close_connection = True
        self.lock, self.acked, self.alive = threading.Lock(), True, True
        R.clients.append(self.connection)
        threading.Thread(target=self.feed, daemon=True).start()
        try:
            while self.alive:
                op, data = self.read()
                if op == 8: break
                if op == 9: self.write(10, data)
                if op == 1: self.told(data.decode())
        except (OSError, EOFError): pass
        self.alive = False
        R.clients.remove(self.connection)

    def exactly(self, n):
        b = self.rfile.read(n)
        if len(b) < n: raise EOFError
        return b

    def read(self):
        a, b = self.exactly(2)
        n = b & 127
        if n == 126: n, = struct.unpack('>H', self.exactly(2))
        elif n == 127: n, = struct.unpack('>Q', self.exactly(8))
        mask = self.exactly(4) if b & 128 else bytes(4)
        return a & 15, bytes(c ^ mask[i & 3] for i, c in enumerate(self.exactly(n)))

    def write(self, op, data):
        n = len(data)
        head = bytes((128 | op,)) + (bytes((n,)) if n < 126 else struct.pack('>BH', 126, n) if n < 65536 else struct.pack('>BQ', 127, n))
        with self.lock: self.connection.sendall(head + data)

    def say(self, o): self.write(1, json.dumps(o).encode())

    def told(self, t):
        if t == 'ack':
            self.acked = True
            return
        R.commands.append(t)
        w, ok, why = t.split(), True, ''
        if w[0] == 'watch':
            mhz = float(w[1])
            if any(abs(c['mhz'] - mhz) < 1 and not c['ok'] for c in CHANNELS): ok, why = False, f'{mhz:.0f} MHz is out of reach'
            else: R.mode, R.watch = 'watch', int(mhz)
        elif w[0] == 'view': return  # no window here: the page draws
        elif w[0] == 'scan': R.mode, R.found, R.scan_at = 'scan', [], time.time()
        elif w[0] == 'stop': R.mode, R.watch = 'idle', 0
        elif w[0] == 'set': R.set = R.set | {w[1]: w[2]}
        elif w[0] == 'quit':
            self.say({'ev': 'reply', 'cmd': 'quit', 'ok': True, 'text': ''})
            if EXITS: os._exit(0)
            self.connection.shutdown(2)
            return
        else: ok, why = False, 'unknown command'
        self.say({'ev': 'reply', 'cmd': w[0], 'ok': ok, 'text': why})

    def feed(self):
        n, next_status, next_frame = 0, 0, 0
        try:
            self.say({'ev': 'log', 'text': 'mock receiver, made-up pictures'})
            while self.alive:
                t = time.time()
                if R.state != 'silent' and t >= next_status:
                    next_status = t + .5
                    self.say(status())
                live = R.state == 'live' and R.mode == 'watch' and any(abs(a[0] - R.watch) < 4 for a in on_air())
                if live and self.acked and t >= next_frame:
                    next_frame, self.acked, n = t + .2, False, n + 1
                    self.write(2, frame(n))
                time.sleep(.02)
        except OSError: self.alive = False


if __name__ == '__main__':
    p = argparse.ArgumentParser()
    p.add_argument('--port', type=int, default=8088)
    p.add_argument('--state', default='live')
    p.add_argument('--origin')
    p.add_argument('--exits', action='store_true')
    a = p.parse_args()
    R.state, ORIGIN, EXITS = a.state, a.origin, a.exits
    print(f'http://127.0.0.1:{a.port}/', flush=True)
    ThreadingHTTPServer(('127.0.0.1', a.port), Handler).serve_forever()
