#!/usr/bin/env python3
"""Phase 8: how many short captures fill a picture, and can each be put in its place without vertical sync in it?

    stitch_sim.py cover               captures and time needed, for each capture length and way of timing them
    stitch_sim.py place [OUT.png]     simulated captures (512 us, 40 MS/s, 10 dB) placed by timestamp and line sync alone
"""
import os
os.environ.setdefault("OPENBLAS_NUM_THREADS", "1")
import sys
import numpy as np
import analyse as A, synth as S

FRAME = {"PAL": 40000.0, "NTSC": 1e6 * 1001 / 30000}


def covered(starts, us, frame, bins=2500):
    """Share of the frame covered after each capture (starts x runs -> starts x runs)."""
    n, runs = starts.shape
    first = np.full((runs, bins), n, np.int32)
    w = int(us / frame * bins)
    for i in range(n - 1, -1, -1):
        b = (starts[i] / frame * bins).astype(int)
        first[np.arange(runs)[:, None], (b[:, None] + np.arange(w)) % bins] = i
    return np.array([(first <= i).mean(1) for i in range(n)])


def cover():
    rng = np.random.default_rng(1)
    print("Captures needed for a whole frame. Time: capture + reading 20,480 words at 5M words/s (4.1 ms) + 0.2 ms.")
    print("std   piece us  best case | random starts: 90%  99%  all (median) | time for 90% / 99% / best case | captures until one shows vertical sync, 50% / 95%")
    for std, fr in FRAME.items():
        broad = 160.0 if std == "PAL" else 190.7
        for us in (1000.0, 512.0, 256.0):
            n = int(fr / us * 12)
            c = covered(rng.uniform(0, fr, (n, 200)), us, fr)
            q = [int(np.median(np.argmax(c >= lv, 0))) + 1 for lv in (0.9, 0.99, 0.9999)]
            cyc = us / 1e3 + 4.1 + 0.2
            best = int(np.ceil(fr / us))
            p = min(1.0, (us - broad / 2) / (fr / 2))     # at least half of the broad pulses inside
            v = [int(np.ceil(np.log(1 - x) / np.log(1 - p))) for x in (0.5, 0.95)]
            print(f"{std:5s} {us:7.0f}  {best:8d}  | {q[0]:20d} {q[1]:4d} {q[2]:4d}          | {q[0] * cyc / 1e3:.2f} s / {q[1] * cyc / 1e3:.2f} s / {best * cyc / 1e3:.2f} s "
                  f"        | {v[0]} / {v[1]}")
    print("\nCaptures back to back at a fixed cycle, PAL, 512 us: how the share covered depends on the cycle")
    for cyc in (4600.0, 4812.0, 5000.0, 5120.0, 4571.4, 4640.0):
        c = covered((np.arange(400)[:, None] * cyc) % 40000.0, 512.0, 40000.0)[:, 0]
        g = lambda lv: str(int(np.argmax(c >= lv)) + 1) if c[-1] >= lv else "never"
        print(f"  every {cyc / 1e3:.3f} ms: 90% after {g(0.9)}, 99% after {g(0.99)}; after 400: {c[-1]:.0%}")


def capture_set(n, rng, snr, ppm, content="texture", gap=4600.0):
    """n captures at increasing true times; what the receiver knows of each: IQ."""
    t = 1e4 + np.cumsum(gap + rng.uniform(0, 700.0, n))
    return t, [S.make(fs=40e6, ms=0.512, snr=snr, seed=77, start_us=ti, ppm=ppm, content=content, dev=6)[0] for ti in t]


def place(stamp, sync, low, us=512.0):
    """Line number (0-624) and line start of each capture, from its timestamp, its line sync and its long pulses."""
    s = stamp + np.array([q["phase_us"] for q in sync])
    ppm = np.arange(-150, 150.1, 0.25)
    T = 64.0 * (1 + ppm * 1e-6)
    sc = np.abs(np.exp(2j * np.pi * s[None] / T[:, None]).mean(1))
    T = T[np.argmax(sc)]
    ph = np.angle(np.exp(2j * np.pi * s / T).mean()) / (2 * np.pi) * T
    k = np.rint((s - ph) / T).astype(int)
    # share of each half line spent at the tip, over all captures; the broad pulses show where the frame begins
    acc, cnt = np.zeros(1250), np.zeros(1250)
    for i, y in enumerate(low):
        t0 = k[i] * T - sync[i]["phase_us"]           # grid time of the capture's first sample
        tt = t0 + np.arange(len(y)) * us / len(y)
        h = np.floor(tt / (T / 2)).astype(int) % 1250
        np.add.at(acc, h, y)
        np.add.at(cnt, h, 1)
    m = np.where(cnt > 0, acc / np.maximum(cnt, 1), 0.08)
    tpl = np.zeros(1250)
    tpl[5:10] = tpl[630:635] = 1
    score = np.array([np.dot(np.roll(tpl, 2 * o), m) for o in range(625)])
    o = int(np.argmax(score))
    rest = np.max(np.delete(score, [(o + d) % 625 for d in (-2, -1, 0, 1, 2)]))
    return (k - o) % 625, T, sc.max(), score[o], rest


def place_all(png):
    rng = np.random.default_rng(5)
    ppm = 37.0
    print("captures, SNR, timestamp error (rms) -> right line, line period error, frame start found (score, runner-up)")
    for n, snr in ((60, 10), (120, 10), (240, 10), (240, 3)):
        t, caps = capture_set(n, rng, snr, ppm)
        ok, sync, low, keep = [], [], [], []
        for i, x in enumerate(caps):
            y, fy = A.band(x - x.mean(), 40e6, 9e6)
            q = A.line_sync(y, fy)
            if A.judge_sync(q)[0] != "PASS" and not (q["z"] > 6 and abs(q["period"] - 64) < 0.2):
                continue
            d = A.discriminate(y, fy)
            j = int(q["phase_us"] * fy / 1e6)
            tip = np.median(d[j + 15: j + 80])
            keep.append(i)
            sync.append(q)
            low.append(((d * q["sign"]) < tip * q["sign"] + 0.5 * q["depth"]).astype(float))
        true = np.floor((t[keep] + np.array([q["phase_us"] for q in sync]) + 30.0) / (64.0 * (1 + ppm * 1e-6))).astype(int) % 625
        for jit in (1.0, 5.0, 10.0, 15.0, 25.0):
            res = []
            for rep in range(20):
                k, T, co, s1, s2 = place(t[keep] + rng.normal(0, jit, len(keep)), sync, low)
                res.append((np.mean(k == true), abs(T / 64.0 - 1 - ppm * 1e-6) * 1e6, s1, s2))
            r = np.array(res)
            print(f"  {n:4d} ({len(keep)} with sync) {snr:3d} dB {jit:5.1f} us -> {r[:, 0].mean():6.1%} (all right in {np.mean(r[:, 0] == 1):.0%} of 20 tries), "
                  f"{np.median(r[:, 1]):.1f} ppm, {r[:, 2].mean():.1f} against {r[:, 3].mean():.1f}", flush=True)
        if png and n == 240 and snr == 10:
            k, T, *_ = place(t[keep] + rng.normal(0, 3.0, len(keep)), sync, low)
            im, w = np.zeros((625, 640)), np.zeros((625, 640))
            for i, q, l in zip(keep, sync, k):
                y, fy = A.band(caps[i] - caps[i].mean(), 40e6, 9e6)
                d = A.discriminate(y, fy, 0.2) * q["sign"]
                g = l * 64.0 + np.arange(len(d)) / fy * 1e6 - q["phase_us"]
                a, b = np.floor(g / 64.0).astype(int) % 625, ((g % 64.0) * 10).astype(int)
                np.add.at(im, (a, b), d)
                np.add.at(w, (a, b), 1)
            import matplotlib
            matplotlib.use("Agg")
            import matplotlib.image as mi
            v = im / np.maximum(w, 1)
            v = np.concatenate([v[0:312], v[312:624]], 1)     # the two fields side by side
            mi.imsave(png, v, cmap="gray")
            print(f"  picture of it: {png}, {np.mean(w > 0):.0%} of the frame filled")


if __name__ == "__main__":
    if sys.argv[1:2] == ["place"]:
        place_all(sys.argv[2] if len(sys.argv) > 2 else None)
    else:
        cover()
