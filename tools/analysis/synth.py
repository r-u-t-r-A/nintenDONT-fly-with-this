#!/usr/bin/env python3
"""Synthetic analog FPV captures: PAL/NTSC video -> FM -> channel filter -> noise -> .cs16 + .json.

    synth.py OUT.cs16 --std pal --ms 1 --snr 15 --offset 0.5e6 --fs 20e6
    synth.py OFF.cs16 --kind noise                      (VTX off, same noise floor as --snr of the "on" file)
    synth.py OUT.raw --raw                              (raw 32-bit words as unpack.py's default layout reads them)

SNR = signal power / noise power in 18 MHz (the "full channel" SNR of the plan), at any rate and channel width.
The noise floor is fixed at --noise-rms ADC counts, so files made with different --snr share one floor.
"""
import argparse, json, os
import numpy as np
from scipy import signal as sg

STD = {  # line us, half lines per frame, equalising, broad, picture start/end, subcarrier, burst start/end
    "pal": dict(T=64.0, hl=1250, eq=5, br=5, pic=(10.5, 62.5), fsc=4433618.75, burst=(5.6, 7.85)),
    "ntsc": dict(T=1e6 / (4.5e6 / 286), hl=1050, eq=6, br=6, pic=(9.4, 62.0), fsc=315e6 / 88, burst=(5.3, 7.8)),
}
CONTENTS = ("bars", "texture", "flat", "black", "ramp")


def composite(t_us, std, content, rng, ppm=0.0):
    """Composite video at times t_us (0 = start of a frame's vertical interval). Sync tip -0.4, blank 0, white 1."""
    s = STD[std]
    T = s["T"] * (1 + ppm * 1e-6)
    u = t_us / (T / 2)
    g = np.floor(u).astype(np.int64)
    ph = (u - g) * (s["T"] / 2)                  # us since the half line began
    h = g % s["hl"]
    fld = h % (s["hl"] // 2)                      # half line within the field; the 2nd field starts half a line off
    vbi = fld < 2 * s["eq"] + s["br"]
    broad = vbi & (fld >= s["eq"]) & (fld < s["eq"] + s["br"])
    y = np.zeros(len(t_us), np.float32)
    x = ph + (h & 1) * (s["T"] / 2)               # us since the line began
    line = h // 2
    act = ~vbi & (fld > 2 * s["eq"] + s["br"] + 20) & (x >= s["pic"][0]) & (x < s["pic"][1])
    pos = (x - s["pic"][0]) / (s["pic"][1] - s["pic"][0])
    w = 2 * np.pi * s["fsc"] * t_us * 1e-6
    vs = np.where(line & 1, -1.0, 1.0) if std == "pal" else np.ones(len(t_us))
    if content == "bars":
        b = np.clip((pos * 8).astype(int), 0, 7)
        R, G, B = (0.75 * np.array(c, float) for c in
                   ([1, 1, 0, 0, 1, 1, 0, 0], [1, 1, 1, 1, 0, 0, 0, 0], [1, 0, 1, 0, 1, 0, 1, 0]))
        Y = 0.299 * R + 0.587 * G + 0.114 * B
        U, V = 0.492 * (B - Y), 0.877 * (R - Y)
        p = Y[b] - U[b] * np.cos(w) + vs * V[b] * np.sin(w)
    elif content == "texture":                    # a camera-like picture: smooth 2-D random blobs, soft edges, chroma
        im = sg.fftconvolve(rng.standard_normal((80, 160)), np.outer(np.hanning(9), np.hanning(7)), "same")
        im = np.clip(0.45 + 0.28 * im / im.std(), 0.02, 1.0)
        fy = (fld / (s["hl"] // 2)) * 78
        fx = np.clip(pos, 0, 1) * 158
        i, j = fy.astype(int), fx.astype(int)
        a = fx - j
        p = im[i, j] * (1 - a) + im[i, j + 1] * a + 0.08 * np.cos(w + 4 * pos)
    elif content == "flat":
        p = np.full(len(t_us), 0.5)
    elif content == "black":
        p = np.full(len(t_us), 0.03)
    else:
        p = pos
    y = np.where(act, p, 0.0)
    bu = ~vbi & (x >= s["burst"][0]) & (x < s["burst"][1])
    y = np.where(bu, 0.2 * np.cos(w - vs * (np.pi / 4 if std == "pal" else 0)), y)
    sync = np.where(vbi, np.where(broad, ph < s["T"] / 2 - 4.7, ph < 2.35), x < 4.7)
    return np.where(sync, -0.4, y).astype(np.float32)


def channel_filter(fs, fs_out, bw):
    """FIR low-pass at +-bw/2 (-6 dB), run at fs."""
    n = int(round(6.0e-6 / 2 * fs / 1.5)) | 1     # ~2 us long: a ~1.5 MHz transition, like a wifi baseband filter
    cut = min(bw / 2, 0.495 * fs_out)
    return sg.firwin(n, cut, fs=fs, window=("kaiser", 6.0))


def tidy(x, taps, dec):
    return sg.upfirdn(taps, x, 1, dec)


def make(kind="video", std="pal", ms=1.0, fs=20e6, snr=20.0, offset=0.0, bw=18e6, dev=6.0, content="bars",
         seed=0, start_us=None, noise_rms=30.0, bits=12, dc=0.0, ppm=0.0, invert=False, audio=0.0, tone=15734.0,
         quantise=True):
    """Returns (complex64 in ADC counts, info). dev: MHz from sync tip to white (sync depth is 2/7 of it)."""
    rng = np.random.default_rng(seed)
    n = int(round(ms * 1e-3 * fs))
    up = max(1, int(round(80e6 / fs)))
    fi = fs * up
    taps = channel_filter(fi, fs, bw)
    pad = len(taps)
    m = n * up + 2 * pad
    pick = slice(pad // up + 1, pad // up + 1 + n)
    if start_us is None:
        start_us = rng.uniform(0, STD[std]["T"] * STD[std]["hl"] / 2)
    t_us = start_us + (np.arange(m) - pad - pad // 2) / fi * 1e6
    ns = (rng.standard_normal(m) + 1j * rng.standard_normal(m)).astype(np.complex64)
    ns = tidy(ns, taps, up)[pick]
    ns *= noise_rms * np.sqrt(max(1.0, bw / 18e6)) / np.sqrt(np.sum(taps ** 2) * 2)
    amp = noise_rms * 10 ** (snr / 20)
    if kind == "noise":
        x = np.zeros(n, np.complex64)
    else:
        if kind == "video":
            v = composite(t_us, std, content, rng, ppm)
            v = sg.fftconvolve(v, sg.firwin(129, 5.5e6, fs=fi), "same")
            v = v - v.mean() if ms > 0.2 else v - 0.25   # AC coupled: the mean sits on the carrier
            f = v / 1.4 * dev * 1e6
            if audio:
                f = f + audio * 1e6 * np.cos(2 * np.pi * 6.5e6 * t_us * 1e-6)
            f = -f if invert else f
        elif kind == "carrier":
            f = np.zeros(m)
        elif kind == "sinefm":                     # a tone near line rate: periodic, but not sync
            f = 0.5 * dev * 1e6 * np.sin(2 * np.pi * tone * t_us * 1e-6)
        elif kind in ("ofdm", "wifi"):             # a digital video link / bursty wifi: 16.6 MHz of noise
            z = (rng.standard_normal(m) + 1j * rng.standard_normal(m)).astype(np.complex64)
            z = sg.fftconvolve(z, sg.firwin(257, 8.3e6, fs=fi), "same")
            if kind == "wifi":
                gate = np.repeat(rng.random(m // int(fi * 50e-6) + 2) < 0.5, int(fi * 50e-6))[:m]
                z = z * gate
            f = None
        else:
            raise ValueError(kind)
        if f is not None:
            z = np.exp(1j * (2 * np.pi * np.cumsum(f + offset) / fi + rng.uniform(0, 2 * np.pi))).astype(np.complex64)
        elif offset:
            z = z * np.exp(2j * np.pi * offset / fi * np.arange(m))
        x = tidy(z, taps, up)[pick]
        x = x * (amp / max(1e-9, np.sqrt(np.mean(np.abs(x) ** 2))))
    x = x + ns + dc * (1 + 0.5j)
    if quantise:
        fsd = 2 ** (bits - 1)
        x = (np.clip(np.round(x.real), -fsd, fsd - 1) + 1j * np.clip(np.round(x.imag), -fsd, fsd - 1))
    info = dict(kind=kind, std=std, snr_db=snr, offset_hz=offset, start_us=start_us, bits=bits, content=content)
    return x.astype(np.complex64), info


def long_blocks(kind, std, ms, fs, snr, offset, bw, dev, content, seed, start_us, noise_rms, bits, dc, ppm, invert,
                block=100_000):
    """A long capture as blocks of ADC counts, in little memory. The phase of the FM runs on from block to block."""
    rng = np.random.default_rng(seed)
    up = max(1, int(round(80e6 / fs)))
    fi = fs * up
    taps, lp = channel_filter(fi, fs, bw), sg.firwin(129, 5.5e6, fs=fi)
    half = len(taps) // 2
    pv = half + 64
    if start_us is None:
        start_us = rng.uniform(0, STD[std]["T"] * STD[std]["hl"] / 2)
    n, amp, fsd, phase, mean, gain = int(round(ms * 1e-3 * fs)), noise_rms * 10 ** (snr / 20), 2 ** (bits - 1), 0.0, None, None
    g = noise_rms * np.sqrt(max(1.0, bw / 18e6)) / np.sqrt(np.sum(taps ** 2) * 2)
    for n0 in range(0, n, block):
        nb = min(block, n - n0)
        m = (nb - 1) * up + 1 + 2 * half              # internal samples that these nb outputs need
        z = rng.standard_normal((m, 2), np.float32).view(np.complex64)[:, 0]
        x = np.convolve(z, taps, "valid")[::up] * g
        if kind != "noise":
            f = np.zeros(nb * up + 2 * half)
            if kind == "video":
                t = start_us + (n0 * up - pv + np.arange(nb * up + 2 * pv)) / fi * 1e6
                v = np.convolve(composite(t, std, content, np.random.default_rng(seed + 1), ppm), lp, "valid")
                mean = float(v.mean()) if mean is None else mean
                f = (v - mean) / 1.4 * dev * 1e6 * (-1 if invert else 1)
            ph = phase + 2 * np.pi * np.cumsum(f + offset) / fi
            phase = ph[nb * up - 1] % (2 * np.pi)     # where the next block's first sample steps from
            y = np.convolve(np.exp(1j * ph[:m]).astype(np.complex64), taps, "valid")[::up]
            gain = amp / np.sqrt(np.mean(np.abs(y) ** 2)) if gain is None else gain
            x = x + gain * y
        x = x + dc * (1 + 0.5j)
        yield np.clip(np.round(x.real), -fsd, fsd - 1) + 1j * np.clip(np.round(x.imag), -fsd, fsd - 1)


def write_long(path, fs, centre_hz, bits, blocks, **extra):
    n = 0
    with open(path, "wb") as f:
        for x in blocks:
            o = np.empty(2 * len(x), "<i2")
            o[0::2], o[1::2] = x.real * 2.0 ** (16 - bits), x.imag * 2.0 ** (16 - bits)
            o.tofile(f)
            n += len(x)
    write_side(path, n, fs, centre_hz, bits, **extra)
    return n


def fft_blocks(x, n=64, order="bitrev"):
    """What the firmware's spectrum path would store: the FFT of each n samples, bins in bit-reversed order."""
    X = np.fft.fft(x[: len(x) // n * n].reshape(-1, n), axis=1) / np.sqrt(n)
    if order == "bitrev":
        X = X[:, [int(format(i, "b").zfill(int(np.log2(n)))[::-1], 2) for i in range(n)]]
    X = X.ravel()
    return (np.round(X.real) + 1j * np.round(X.imag)).astype(np.complex64)


def write_cs16(path, x, fs, centre_hz=5785e6, bits=12, **extra):
    """.cs16 as wsdr_probe writes it (left-justified in 16 bits, I first) plus the sidecar kp_replay reads."""
    sh = 2.0 ** (16 - bits)
    o = np.empty(2 * len(x), "<i2")
    o[0::2] = np.clip(np.round(x.real * sh), -32768, 32767)
    o[1::2] = np.clip(np.round(x.imag * sh), -32768, 32767)
    o.tofile(path)
    write_side(path, len(x), fs, centre_hz, bits, **extra)


def write_side(path, n, fs, centre_hz, bits, **extra):
    side = dict(sample_rate=float(fs), centre_hz=float(centre_hz), format="cs16", samples=int(n), adc_bits=int(bits), **extra)
    with open(os.path.splitext(path)[0] + ".json", "w") as f:
        json.dump(side, f, indent=1)


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("out")
    a.add_argument("--kind", default="video", choices=["video", "noise", "carrier", "sinefm", "ofdm", "wifi"])
    a.add_argument("--std", default="pal", choices=list(STD))
    a.add_argument("--content", default="bars", choices=CONTENTS)
    for k, d, h in (("ms", 0.512, "length"), ("fs", 40e6, "Hz"), ("snr", 20.0, "full-channel dB"), ("offset", 0.0, "carrier offset, Hz"),
                    ("bw", 18e6, "channel filter, Hz (18e6 clips an FPV signal's edges)"), ("dev", 6.0, "sync tip to white, MHz"),
                    ("noise-rms", 30.0, "noise floor, ADC counts"), ("dc", 0.0, "ADC counts"), ("ppm", 0.0, "VTX camera clock error"),
                    ("audio", 0.0, "6.5 MHz subcarrier deviation, MHz"), ("centre", 5785e6, "Hz")):
        a.add_argument("--" + k, type=float, default=d, help=h)
    a.add_argument("--start-us", type=float, help="position in the frame (default: random)")
    a.add_argument("--bits", type=int, default=12)
    a.add_argument("--seed", type=int, default=0)
    a.add_argument("--invert", action="store_true", help="sync at the high-frequency end (or a mirrored spectrum)")
    a.add_argument("--raw", action="store_true", help="write raw 32-bit words (12-bit I low half, Q high half, conjugated) instead")
    a.add_argument("--fft", type=int, default=0, metavar="N", help="store FFT bins in N-word blocks, as the firmware's spectrum path does")
    p = a.parse_args()
    if p.ms > 5:
        if p.raw or p.fft or p.audio or p.kind not in ("video", "carrier", "noise"):
            a.error("over 5 ms: only video, carrier or noise, without --raw, --fft or --audio")
        info = dict(kind=p.kind, std=p.std, snr_db=p.snr, offset_hz=p.offset, content=p.content)
        n = write_long(p.out, p.fs, p.centre, p.bits, long_blocks(p.kind, p.std, p.ms, p.fs, p.snr, p.offset, p.bw, p.dev,
                       p.content, p.seed, p.start_us, p.noise_rms, p.bits, p.dc, p.ppm, p.invert), synth=info)
        print(p.out, n, "samples", info)
        return
    x, info = make(p.kind, p.std, p.ms, p.fs, p.snr, p.offset, p.bw, p.dev, p.content, p.seed, p.start_us, p.noise_rms,
                   p.bits, p.dc, p.ppm, p.invert, p.audio)
    if p.fft:
        x = fft_blocks(x, p.fft)
    if p.raw:
        i, q = x.real.astype(np.int64) & 0xffff, (-x.imag).astype(np.int64) & 0xffff
        (i | q << 16).astype("<u4").tofile(p.out)
    else:
        write_cs16(p.out, x, p.fs, p.centre, p.bits, synth=info)
    print(p.out, len(x), "samples", info)


if __name__ == "__main__":
    main()
