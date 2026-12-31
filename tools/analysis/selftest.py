#!/usr/bin/env python3
"""Tests of synth.py, unpack.py and analyse.py on synthetic data. Each part takes one to two minutes on 3 processes.

    selftest.py false [N] [G]    captures without video: how often phases 5 and 6 pass wrongly, and the law z follows
    selftest.py sens [N] [G]     share of PASS against SNR
    selftest.py cases            rates, offsets, filters, clipping, DC, polarity, wrong rate, word layouts, FFT output
G is the capture: 40 (default; 512 us at 40 MS/s), 80 (256 us at 80 MS/s, 40 MHz channel, VTX at -10 MHz), 20 (1 ms at 20 MS/s).
"""
import os
os.environ.setdefault("OPENBLAS_NUM_THREADS", "1")
import subprocess, sys, tempfile, time
from concurrent.futures import ProcessPoolExecutor
import numpy as np
import analyse as A, synth as S, unpack as U

HERE = os.path.dirname(os.path.abspath(__file__))
_off = {}
GEO = {"40": dict(fs=40e6, ms=0.512, bw=18e6), "40w": dict(fs=40e6, ms=0.512, bw=36e6),
       "80": dict(fs=80e6, ms=0.256, bw=36e6, offset=-10e6), "20": dict(fs=20e6, ms=1.0, bw=18e6)}


def off(fs, ms, bw, dc, floor):
    k = (fs, ms, bw, dc, floor)
    if k not in _off:
        _off[k] = [S.make("noise", fs=fs, ms=ms, bw=bw, dc=dc, noise_rms=floor, seed=10 ** 6 + i)[0] for i in range(3)]
    return _off[k]


def one(kw):
    kw = dict(kw)
    shift, fft = kw.pop("shift", 0.0), kw.pop("fft", 0)
    fs, ms, bw = kw.setdefault("fs", 20e6), kw.setdefault("ms", 1.0), kw.setdefault("bw", 18e6)
    x, o = S.make(**kw)[0], off(fs, ms, bw, kw.get("dc", 0.0), kw.get("noise_rms", 30.0))
    if fft:
        x, o = S.fft_blocks(x, fft), [S.fft_blocks(q, fft) for q in o]
    r = A.analyse(x, fs, o, kw.get("bits", 12), shift=shift)
    s = r["sync"] or dict(z=np.nan, period=np.nan, lines=0, found=0)
    return r["p5"][0], r["p6"][0], s["z"], s["period"], r.get("snr"), r["p5"][1], r["p6"][1], r["fft"][0], s.get("sign", 0)


def geo(g, **kw):
    q = dict(GEO[g], **kw)
    q["offset"] = GEO[g].get("offset", 0) + kw.get("offset", 0)
    return dict(q, shift=GEO[g].get("offset", 0))


def false(pool, n, g):
    rng = np.random.default_rng(1)
    zs = []
    for name, mk in {
        "noise, usual channel": lambda i: dict(kind="noise", seed=i),
        "noise, 8 MHz channel": lambda i: dict(kind="noise", seed=i, bw=8e6),
        "bare carrier, SNR -5..40 dB, +-4 MHz": lambda i: dict(kind="carrier", seed=i, snr=rng.uniform(-5, 40), offset=rng.uniform(-4e6, 4e6)),
        "sine FM, 5-100 kHz": lambda i: dict(kind="sinefm", seed=i, snr=rng.uniform(5, 35), tone=rng.uniform(5e3, 1e5)),
        "sine FM, 15.3-16 kHz": lambda i: dict(kind="sinefm", seed=i, snr=rng.uniform(5, 35), tone=rng.uniform(15300, 16000), dev=rng.uniform(1, 12)),
        "digital video (OFDM noise)": lambda i: dict(kind="ofdm", seed=i, snr=rng.uniform(0, 30)),
        "bursty wifi": lambda i: dict(kind="wifi", seed=i, snr=rng.uniform(0, 30)),
    }.items():
        m = n if name.startswith("noise, usual") else n // 8
        r = list(pool.map(one, [geo(g, **mk(i)) for i in range(m)], chunksize=16))
        z = np.array([q[2] for q in r])
        print(f"{name:38s} {m:5d} runs: phase 5 PASS {sum(q[0] == 'PASS' for q in r):4d}, phase 6 PASS {sum(q[1] == 'PASS' for q in r)}, "
              f"called FFT {sum(q[7] > 0 for q in r)}, z median {np.median(z):.2f} max {z.max():.2f}", flush=True)
        if name.startswith("noise, usual"):
            zs = z
    sc = np.std(zs) * np.sqrt(6) / np.pi
    lo = np.mean(zs) - 0.5772 * sc
    print(f"Gumbel fit to noise: location {lo:.3f} scale {sc:.3f}; threshold now {A.z_pass(GEO[g]['ms'] * 1e3):.2f}, crossed by "
          f"{-np.expm1(-np.exp(-(A.z_pass(GEO[g]['ms'] * 1e3) - lo) / sc)):.1e} of noise captures")
    for q in (0.99, 0.999):
        print(f"   {q:.1%} of noise below {np.quantile(zs, q):.2f} (fit {lo - sc * np.log(-np.log(q)):.2f})")


def sens(pool, n, g):
    print("SNR dB | PAL: right, wrong standard, FAIL | NTSC: right, wrong, FAIL | median z | phase 5 PASS | called FFT")
    for snr in (-6, -5, -4, -3, -2, -1, 0, 1, 2, 3, 4, 6, 8, 10, 20):
        row, zz, p5, ff = [], [], 0, 0
        for std in ("pal", "ntsc"):
            r = list(pool.map(one, [geo(g, std=std, snr=snr, seed=i, content=S.CONTENTS[i % 5], offset=((i * 37) % 21 - 10) * 1e5) for i in range(n)], chunksize=8))
            ok = sum(q[1] == "PASS" and q[6].startswith(std.upper()) for q in r)
            ps = sum(q[1] == "PASS" for q in r)
            row.append(f"{ok / n:6.1%} {(ps - ok) / n:6.1%} {1 - ps / n:6.1%}")
            zz += [q[2] for q in r]
            p5 += sum(q[0] == "PASS" for q in r)
            ff += sum(q[7] > 0 for q in r)
        print(f"{snr:5d}  | {row[0]} | {row[1]} | {np.median(zz):6.1f} | {p5 / 2 / n:6.1%} | {ff}", flush=True)


def cases(pool, _, g):
    n = 40
    bad = 0
    def share(name, want5, want6, **kw):
        nonlocal bad
        r = list(pool.map(one, [dict(kw, seed=i, content=S.CONTENTS[i % 5], std=("pal", "ntsc")[i % 2]) for i in range(n)], chunksize=4))
        a, b = np.mean([q[0] == "PASS" for q in r]), np.mean([q[1] == "PASS" for q in r])
        ok = (want5 is None or abs(a - want5) <= 0.1) and (want6 is None or abs(b - want6) <= 0.1)
        bad += not ok
        why = next((q[6] for q in r if (q[1] == "PASS") != (want6 == 1)), "") or ""
        print(f"{'ok  ' if ok else 'BAD '} {name:42s} phase 5 {a:4.0%}, phase 6 {b:4.0%}  {why if not ok else ''}", flush=True)
    share("10 dB, 20 MS/s", 1, 1, snr=10)
    share("10 dB, 40 MS/s, 36 MHz channel", 1, 1, snr=10, fs=40e6, bw=36e6)
    share("10 dB, 80 MS/s, 72 MHz channel", 1, 1, snr=10, fs=80e6, bw=72e6)
    share("10 dB, 16.8 MHz channel", 1, 1, snr=10, bw=16.8e6)
    share("10 dB, wide VTX (9 MHz tip to white)", 1, 1, snr=10, dev=9)
    share("10 dB, narrow VTX (3 MHz)", 1, 1, snr=10, dev=3)
    share("10 dB, carrier +3 MHz", 1, 1, snr=10, offset=3e6)
    share("10 dB, sync at the high end", 1, 1, snr=10, invert=True)
    share("10 dB, 6.5 MHz audio", 1, 1, snr=10, audio=1.0)
    share("10 dB, DC 300 counts", 1, 1, snr=10, dc=300.0)
    share("35 dB, hard clipped (12 bit)", None, 1, snr=35, noise_rms=60)
    share("10 dB, 2 counts of noise", 1, 1, snr=10, noise_rms=2)
    share("10 dB, 0.8 ms (Pi's 16,000 words)", 1, 1, snr=10, ms=0.8)
    share("10 dB, 0.5 ms", 1, None, snr=10, ms=0.5)
    share("10 dB, 0.1 ms: phase 6 cannot be judged", 1, 0, snr=10, ms=0.1)
    share("10 dB, 40 MS/s 512 us", 1, 1, snr=10, fs=40e6, ms=0.512)
    share("10 dB, 40 MS/s 512 us, 36 MHz wide tap", 1, 1, snr=10, fs=40e6, ms=0.512, bw=36e6)
    share("10 dB, 80 MS/s 256 us, VTX at -10", 1, 1, snr=10, fs=80e6, ms=0.256, bw=36e6, offset=-10e6, shift=-10e6)
    share("10 dB, 160 MS/s 128 us, VTX at +10", 1, 0, snr=10, fs=160e6, ms=0.128, bw=72e6, offset=10e6, shift=10e6)
    share("10 dB, 40 MS/s, VTX at -10, not told", 0, None, snr=10, fs=40e6, ms=0.512, bw=36e6, offset=-10e6)
    for k, fs, ms, bw in ((64, 20e6, 1.0, 18e6), (128, 40e6, 0.512, 36e6), (64, 40e6, 0.512, 18e6), (256, 80e6, 0.256, 72e6)):
        for snr in (3, 10, 25):
            r = list(pool.map(one, [dict(snr=snr, fs=fs, ms=ms, bw=bw, fft=k, seed=i, content=S.CONTENTS[i % 5], std=("pal", "ntsc")[i % 2]) for i in range(n)], chunksize=4))
            hit, ps = np.mean([q[7] > 0 for q in r]), sum(q[0] == "PASS" or q[1] == "PASS" for q in r)
            ok = ps == 0 and hit > 0.9
            bad += not ok
            print("ok  " if ok else "BAD ", f"FFT output, {k}-word blocks, {fs / 1e6:g} MS/s, {snr} dB: called FFT {hit:.0%}, any PASS {ps}", flush=True)
    for snr in (3, 10):
        for inv in (False, True):
            r = list(pool.map(one, [geo("40", snr=snr, seed=i, invert=inv, content=S.CONTENTS[i % 5], std=("pal", "ntsc")[i % 2]) for i in range(200)], chunksize=8))
            r = [q for q in r if q[1] == "PASS"]
            hit = np.mean([q[8] == (-1 if inv else 1) for q in r])
            bad += hit < 0.95
            print("ok  " if hit >= 0.95 else "BAD ", f"polarity right, 40 MS/s, {snr} dB, {'high' if inv else 'low'} end: {hit:.1%} of {len(r)} PASS", flush=True)
    # wrong rate in the sidecar: never a PASS, and a hint
    x = S.make(fs=40e6, bw=36e6, snr=20, seed=3)[0]
    v, h = A.judge_sync(A.line_sync(*A.band(x, 20e6, 9e6))), A.rate_hint(x, 20e6)
    ok = v[0] != "PASS" and len(h) == 1 and "40 MS/s" in h[0]
    bad += not ok
    print("ok  " if ok else "BAD ", "40 MS/s data labelled 20:", v[0], h)
    for lab in (40e6, 80e6):
        got = [A.analyse(S.make(snr=20, seed=i, ms=lab / 20e6, std=("pal", "ntsc")[i % 2], content=S.CONTENTS[i % 5])[0], lab)["p6"][0] for i in range(20)]
        bad += "PASS" in got
        print("BAD " if "PASS" in got else "ok  ", f"20 MS/s data labelled {lab / 1e6:g}: {got.count('PASS')} of 20 PASS")
    # word layouts, there and back through the command line
    x = S.make(snr=20, seed=4, noise_rms=20, bits=10)[0]
    i, q = x.real.astype(int), x.imag.astype(int)
    with tempfile.TemporaryDirectory() as d:
        for bits, il, ql, fmt, conj, swap in ((16, 0, 16, "twos", 1, 0), (12, 0, 12, "twos", 0, 0), (12, 4, 20, "offset", 1, 0),
                                              (10, 10, 0, "signmag", 0, 1), (13, 0, 16, "twos", 1, 0)):
            a, b = (q, i) if swap else (i, q)
            if conj:
                b = -b
            def enc(v):
                if fmt == "offset":
                    v = v + 2 ** (bits - 1)
                elif fmt == "signmag":
                    v = np.where(v < 0, 2 ** (bits - 1) | -np.maximum(v, -511), v)
                return (v & (2 ** bits - 1)).astype(np.uint32)
            (enc(a) << np.uint32(il) | enc(b) << np.uint32(ql)).astype("<u4").tofile(d + "/r.raw")
            cmd = [sys.executable, HERE + "/unpack.py", d + "/r.raw", d + "/r.cs16", "--bits", str(bits), "--i-lsb", str(il), "--q-lsb", str(ql), "--format", fmt]
            cmd += [] if conj else ["--no-conj"]
            cmd += ["--swap"] if swap else []
            subprocess.run(cmd, check=True, capture_output=True)
            y, side = A.load(d + "/r.cs16")
            ok = np.abs(y - x).max() <= 1.5 if fmt == "signmag" else np.array_equal(x, y)
            bad += not ok
            print("ok  " if ok else "BAD ", "unpack", bits, il, ql, fmt, "conj" if conj else "", "swap" if swap else "")
    print("all as expected" if not bad else f"{bad} NOT as expected")
    return bad


if __name__ == "__main__":
    what = sys.argv[1] if len(sys.argv) > 1 else "cases"
    n = int(sys.argv[2]) if len(sys.argv) > 2 else {"false": 2000, "sens": 60}.get(what, 0)
    t = time.time()
    with ProcessPoolExecutor(3) as pool:
        rc = {"false": false, "sens": sens, "cases": cases}[what](pool, n, sys.argv[3] if len(sys.argv) > 3 else "40")
    print(f"({time.time() - t:.0f} s)")
    sys.exit(1 if rc else 0)
