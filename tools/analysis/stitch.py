#!/usr/bin/env python3
"""stitch.py PREFIX [--pal]: one still picture from many short captures made by grab.py (PREFIX.u32, PREFIX.npt) -> PREFIX.png
Line phase and period come from the chip's timestamps plus each piece's own sync; the frame start from the vertical interval."""
import sys
import numpy as np, scipy.signal as sg, scipy.ndimage as nd
p, pal = sys.argv[1], "--pal" in sys.argv
FS, W, P0 = 40.0, 20000, 64.0 if pal else 63.55556
w = np.fromfile(p + ".u32", "<u4").reshape(-1, W)
t = np.unwrap(np.fromfile(p + ".npt", "<u4").reshape(-1, 2)[:, 0].astype(float), period=2.0 ** 32); t -= t[0]
fir = sg.firwin(81, 3.0, fs=FS).astype(np.float32)               # luma only
def demod(r):
    x = (r << 20).astype(np.int32) / 2.0 ** 20 + 1j * ((r & 0xFFFF0000).astype(np.uint32).view(np.int32) / 65536.0)
    x = x.astype(np.complex64); x -= OFF
    x = sg.fftconvolve(x, sg.firwin(41, 8.5, fs=FS), "same")
    d = np.angle(x[1:] * np.conj(x[:-1])) * FS / 2 / np.pi       # MHz
    return sg.fftconvolve(d, fir, "same").astype(np.float32)
OFF = np.complex64(0)
i0 = (w << np.uint32(20)).view(np.int32) / 2.0 ** 20; q0 = (w & np.uint32(0xFFFF0000)).view(np.int32) / 65536.0
OFF = np.complex64(np.median(i0.mean(1)) + 1j * np.median(q0.mean(1))); del i0, q0
Y = np.stack([demod(r) for r in w])
L = P0 * FS
ph, q, tip, blank = [], [], [], []
for y in Y:
    c = np.concatenate([[0], np.cumsum(y, dtype=float)])
    n = len(y); k = np.arange(400, n - 420)
    pulse = (c[k + 170] - c[k + 20]) / 150                       # 0.5 .. 4.25 us after the edge
    front, back = (c[k - 10] - c[k - 50]) / 40, (c[k + 300] - c[k + 220]) / 80
    s = np.minimum(front, back) - pulse
    m = int(len(k) // L)
    idx = np.rint(np.arange(int(L))[:, None] + L * np.arange(m)[None]).astype(int)
    f = np.median(s[np.minimum(idx, len(s) - 1)], 1)
    b = int(np.argmax(f)); at = k[idx[b]]
    e = []
    lo, hi = np.median(pulse[idx[b]]), np.median(back[idx[b]])
    for a in at:                                                 # falling edge at half height
        v = y[a - 40:a + 41] - (lo + hi) / 2; z = np.flatnonzero((v[:-1] > 0) & (v[1:] <= 0))
        if len(z): z = z[np.argmin(abs(z - 40))]; e.append(a - 40 + z + v[z] / (v[z] - v[z + 1]))
        else: e.append(np.nan)
    e = np.array(e) - L * np.arange(m)
    ph.append(np.nanmedian(e) if np.isfinite(e).any() else np.nan); q.append(f[b]); tip.append(lo); blank.append(hi)
ph, q, tip, blank = map(np.array, (ph, q, tip, blank))
T = t + ph / FS                                                  # time of a line start, chip us
good = np.isfinite(T) & (q > 0.5 * np.median(q))
def coh(P, sel): return np.abs(np.exp(2j * np.pi * T[sel][None] / P[:, None]).mean(1))
es = np.arange(-300e-6, 300e-6, 0.12 * P0 / np.ptp(t)); C = np.concatenate([coh(P0 * (1 + e), good) for e in np.array_split(es, 50)])
P = P0 * (1 + es[np.argmax(C)]); fine = P * (1 + np.linspace(-1, 1, 201) * 0.3 * P0 / np.ptp(t)); P = fine[np.argmax(coh(fine, good))]
phi = np.angle(np.exp(2j * np.pi * T[good] / P).mean()) / 2 / np.pi
r = (T / P - phi + 0.5) % 1 - 0.5
print("%d pieces, %d with clear sync; line period %.5f us (%+.1f ppm), coherence %.3f (chance ~%.3f), residual %.2f us rms" % (
    len(w), good.sum(), P, (P / P0 - 1) * 1e6, C.max(), np.sqrt(np.log(len(C)) / good.sum()), P * np.sqrt(np.mean(r[good & (abs(r) < .1)] ** 2))))
print("tip %.2f MHz, blanking %.2f MHz; pieces within 3 us of the common line grid: %d" % (np.median(tip), np.median(blank), (abs(r) * P < 3).sum()))
tp, bl = np.median(tip), np.median(blank)
# every full line of every piece, on the common grid
wid = 1024; xs = np.linspace(0, P * FS, wid, endpoint=False); N, R = [], []
for i in range(len(w)):
    s0 = T[i] if abs(r[i]) * P < 3 else (np.round(T[i] / P - phi) + phi) * P    # vertical-interval pieces: trust the clock
    if not np.isfinite(s0): s0 = (np.ceil(t[i] / P - phi) + phi) * P
    n0 = int(round(s0 / P - phi)); a = (s0 - t[i]) * FS
    for j in range(-9, 10):
        b = a + j * P * FS
        if b >= 45 and b + P * FS < len(Y[i]) - 45:
            N.append(n0 + j); R.append(np.interp(b + xs, np.arange(len(Y[i])), Y[i]))
N, R = np.array(N), np.array(R, np.float32)
low = (R < (tp + bl) / 2).mean(1)
res = []
for M in ((625, 312, 313, 624, 626) if pal else (525, 262, 263, 524, 526)):
    k = N % M; c = np.bincount(k, minlength=M); mu = np.bincount(k, low, M) / np.maximum(c, 1)
    res.append((1 - np.sum((low - mu[k]) ** 2) / np.sum((low - low.mean()) ** 2) * len(k) / max(1, len(k) - (c > 0).sum()), M))
print("frame length test (share of sync pattern explained):", "  ".join("%d: %.2f" % (m, v) for v, m in res))
M = max(res)[1]; k = N % M
img = np.full((M, wid), np.nan, np.float32)
for m in range(M):
    if (k == m).any(): img[m] = np.median(R[k == m], 0)
have = np.isfinite(img[:, 0]); lw = np.where(have, (img < (tp + bl) / 2).mean(1), 0)
v0 = int(np.argmax(nd.uniform_filter1d(lw, 3, mode="wrap")))
print("lines seen: %d of %d; vertical sync at line %d (low %.0f%% of the line)" % (have.sum(), M, v0, 100 * lw[v0]))
np.savez_compressed(p + ".npz", img=img, tip=tp, blank=bl, v0=v0, M=M)
g = np.clip((np.roll(img, -v0, 0) - tp) / (bl - tp), -0.2, 4.0)
if (~have).any(): i = nd.distance_transform_edt(np.isnan(g), sampling=(1, 100), return_distances=False, return_indices=True); g = g[tuple(i)]
import matplotlib; matplotlib.use("Agg"); import matplotlib.pyplot as plt
half = M // 2
f, ax = plt.subplots(2, 1, figsize=(12, 15))
ax[0].imshow(g, cmap="gray", aspect="auto", vmin=0, vmax=np.nanpercentile(g, 99.5)); ax[0].set_title("raw frame, in line order")
if M > 400:
    F = np.empty((2 * half, wid), np.float32); F[0::2] = g[:half]; F[1::2] = np.roll(g[half:2 * half + 1], 0, 0)[:half]
else: F = g
a = F[(40 if M > 400 else 20):, int(9.8 / P0 * wid):int(62 / P0 * wid)]
ax[1].imshow(a, cmap="gray", aspect="auto", vmin=0.9, vmax=np.nanpercentile(a, 99.5)); ax[1].set_title("woven fields, visible part")
plt.tight_layout(); plt.savefig(p + ".png", dpi=75)
