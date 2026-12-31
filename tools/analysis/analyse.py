#!/usr/bin/env python3
"""Judge raw IQ captures of an analog FPV transmitter: phase 5 (is it there?) and phase 6 (is there line sync?).

    analyse.py on.cs16 --off off.cs16           both phases
    analyse.py on*.cs16 --off off*.cs16         many captures, one line each and a summary
    analyse.py on.cs16                          phase 6 only (phase 5 needs a VTX-off capture)
    analyse.py on.cs16 --shift -10e6            the VTX sits 10 MHz below the tuned centre (default: worked out from
                                                --expect and the sidecar's centre_hz)

Exit code 0: every phase that could be judged passed. 1: one failed. 2: nothing could be judged.
"""
import argparse, json, os, sys
import numpy as np
from scipy import signal as sg

PERIODS = {"PAL": 64.0, "NTSC": 63.5556}
TOL_US = 0.16            # a period this close to a standard's is that standard's
# What noise scores: z follows a Gumbel law (location, scale), by the capture's length in lines. From selftest.py false.
NULLS = ((4.0, 2.447, 0.294), (8.0, 2.603, 0.252), (15.6, 2.757, 0.230))
MIN_LINES = 3.5          # a shorter capture cannot show a period (PULSES of them must be in it)
PULSES = 3
DEPTH = (0.35, 6.0)      # believable sync depth, MHz
CHANNEL = 20e6


def null_law(us):
    n = [q[0] for q in NULLS]
    return tuple(float(np.interp(us / 64.0, n, [q[k] for q in NULLS])) for k in (1, 2))


def z_pass(us):
    loc, sc = null_law(us)
    return loc + 11 * sc                          # noise gets there about once in 30,000 to 60,000 captures


def fft_blocks(x):
    """Is this FFT output (bins in blocks of 64, 128 or 256 words) and not samples over time? The mean power at each
    place in the block then follows the spectrum; over time it is the same at every place, for any signal.
    (block length or 0, unevenness of that mean power, how many times more uneven than chance)."""
    p = np.abs(x) ** 2
    best = (0, 0.0, 0.0)
    for n in (64, 128, 256):
        q = p[: len(p) // n * n].reshape(-1, n)
        if len(q) < 8:
            continue
        m = q.mean(0)
        cv, over = float(m.std() / max(m.mean(), 1e-12)), float(m.var() * len(q) / max(q.var(), 1e-12))
        if cv > 0.25 and over > 4 and over > 1.3 * best[2]:
            best = (n, cv, over)
    return best


def load(path):
    raw = np.fromfile(path, "<i2")
    raw = raw[: len(raw) // 2 * 2].reshape(-1, 2)
    side = {}
    js = os.path.splitext(path)[0] + ".json"
    if os.path.exists(js):
        side = json.load(open(js))
    shift = 16 - side.get("adc_bits", 16)
    x = (raw[:, 0].astype(np.float32) + 1j * raw[:, 1].astype(np.float32)) / 2.0 ** shift
    return x.astype(np.complex64), side


def psd(x, fs, n=256):
    n = min(n, len(x))
    f, p = sg.welch(x, fs, "hann", n, n // 2, return_onesided=False, detrend=False, scaling="spectrum")
    o = np.argsort(f)
    return f[o], p[o] / 1.5                       # /1.5: the window's noise bandwidth, so sum(p) = mean power


def band(x, fs, half, centre=0.0, out=20e6):
    """Move `centre` to 0, keep +-half, decimate to `out` when the rate is a multiple of it."""
    if centre:
        x = x * np.exp(-2j * np.pi * centre / fs * np.arange(len(x))).astype(np.complex64)
    dec = max(1, int(fs // out))
    if half < fs / 2 * 0.98 and fs > 21e6:
        x = np.convolve(x, sg.firwin(int(2.4e-6 * fs) | 1, half, fs=fs), "same")
    return x[::dec], fs / dec


def coherence(x, fs, p_noise):
    """Share of the signal's power in one spectral line over 400 us: ~1 for a bare carrier, less for video."""
    n = int(400e-6 * fs)
    if len(x) < n:
        n = len(x)
    seg = x[: len(x) // n * n].reshape(-1, n)
    pk = (np.abs(np.fft.fft(seg, 4 * n, axis=1)) ** 2).max(1) / n ** 2
    left = np.mean(np.abs(seg) ** 2, 1) - p_noise
    if np.median(left) < 0.1 * p_noise:
        return 0.0                                # nothing above the noise to judge
    return float(np.clip(np.median((pk - p_noise * np.log(n) / n) / np.maximum(left, 1e-9)), 0, 1))


def discriminate(x, fs, win_us=0.8):
    """Instantaneous frequency in MHz: the phase step weighted by power and averaged over win_us before the angle is
    taken. Averaging first keeps the clicks of a weak signal out, which a plain discriminator does not."""
    r = x[1:] * np.conj(x[:-1])
    k = np.hanning(max(3, int(round(win_us * 2 * fs * 1e-6))) + 2)[1:-1]
    return (np.angle(np.convolve(r, k / k.sum(), "same")) * fs / (2 * np.pi) / 1e6).astype(np.float32)


def fold(d, period, step):
    """Mean of d over the lines at each phase, for one period (samples of d)."""
    ph = np.arange(0, period, step)
    k = np.arange(int(np.ceil(len(d) / period)))
    idx = np.rint(ph[:, None] + k[None] * period).astype(np.int32)
    ok = idx < len(d)
    v = np.where(ok, d[np.minimum(idx, len(d) - 1)], 0)
    return ph, v, ok


def line_sync(x, fs, lo=60.0, hi=68.0, only=None):
    """Look for a 4.7 us pulse at one end of the frequency range, a line apart, with no period assumed.
    None: too short. Else z (how far the best pulse stands out of all other places and periods), period, depth ..."""
    d = discriminate(x, fs)
    dec = max(1, int(fs * 0.2e-6))
    y = d[: len(d) // dec * dec].reshape(-1, dec).mean(1)     # one value per 0.2 us
    dt = dec / fs * 1e6
    lines = len(y) * dt / 64.0
    if lines < MIN_LINES:
        return None
    c = np.concatenate([[0], np.cumsum(y, dtype=np.float64)])
    def avg(a, b):                                            # mean of y over [t+a, t+b) us, t = pulse start
        i0, i1 = int(round(a / dt)), int(round(b / dt))
        t = np.arange(len(y))
        ok = (t + i0 >= 0) & (t + i1 <= len(y))
        v = np.full(len(y), np.nan)
        v[ok] = (c[t[ok] + i1] - c[t[ok] + i0]) / (i1 - i0)
        return v
    front, pulse, back = avg(-1.6, -0.2), avg(0.6, 4.2), avg(5.4, 9.4)
    good = np.isfinite(front) & np.isfinite(pulse) & np.isfinite(back)
    a, b = np.argmax(good), len(good) - np.argmax(good[::-1])
    front, pulse, back = front[a:b], pulse[a:b], back[a:b]
    pers = np.arange(lo, hi, dt / lines) / dt                # steps that shift the last line by one value
    nph, K = int(hi / dt) + 1, int(np.ceil((b - a) / (lo / dt)))
    ph = np.arange(nph)
    best = {+1: None, -1: None}
    F3 = np.stack([front - pulse, back - pulse, pulse]).astype(np.float32)
    F3z = np.pad(F3, ((0, 0), (0, nph + int(K * hi / dt) + 2 - (b - a))))
    have = np.zeros(F3z.shape[1], np.float32)
    have[: b - a] = 1
    win = np.lib.stride_tricks.sliding_window_view
    W, H = win(F3z, nph, axis=1), win(have, nph)
    for P in pers:
        o = np.rint(P * np.arange(K)).astype(int)             # where each line starts
        cnt = H[o].sum(0)
        m = W[:, o].sum(1) / np.maximum(cnt, 1)
        use = (cnt >= max(PULSES, int(0.8 * lines) - 1)) & (ph < P)
        for sgn in (1, -1):
            # less by how far the place lies above the lowest one in the line: a dark patch between bright ones can
            # stand out more than the sync does, but only the sync is at the bottom
            low = np.where(use, sgn * m[2], np.inf)
            s = np.where(use, np.minimum(sgn * m[0], sgn * m[1]) - (low - low.min()), -np.inf)
            i = int(np.argmax(s))
            if best[sgn] is None or s[i] > best[sgn][0]:
                best[sgn] = (float(s[i]), float(P), i)
    sgn = max(best, key=lambda s: best[s][0])
    if min(best[1][0], best[-1][0]) > 0.4 * best[sgn][0]:
        # Both ends have a candidate: a bright patch that repeats from line to line looks like sync upside down. Around
        # the real sync the levels before and after are the same (blanking), and all three stay put between lines.
        def unlike(s):
            dep, P, i = best[s]
            t = np.rint(i + P * np.arange(K)).astype(int)
            t = t[t < b - a]
            f, p, k = front[t], pulse[t], back[t]
            return (abs(f.mean() - k.mean()) + f.std() + p.std() + k.std()) / max(dep, 1e-9)
        sgn = min((1, -1), key=unlike)
    depth, P, p0 = best[sgn]
    # the noise of such a mean: how much the lines differ from each other at the same place in the line, all places
    # pooled. (Not the spread over places: a clean picture's own edges would count as noise.)
    var = 0.0
    for c3 in F3[:2]:
        _, v, ok = fold(c3, P, 1.0)
        n = np.maximum(ok.sum(1), 1)
        mu = v.sum(1) / n
        var += np.sum(np.where(ok, v - mu[:, None], 0) ** 2) / max(1, np.sum(n - 1)) / n.mean()
    sd = np.sqrt(var / 2)
    # refine the period with each line's own edges: a straight line through where the pulses lie
    k = np.arange(K)
    at = np.rint(p0 + k * P).astype(int)
    k, at = k[at < b - a], at[at < b - a]
    each = np.minimum(sgn * F3[0][at], sgn * F3[1][at])
    found = each > 0.5 * depth
    # its leading edge: halfway from the level before it to the tip. (The edge keeps the line grid in the vertical
    # interval too, where the pulses' widths change.)
    r = int(1.6 / dt)
    lines_in, pos = [], []
    for kk, t in zip(k[found], at[found]):
        i0 = max(0, t + a - r)
        v = sgn * (y[i0: t + a + r + 1] - 0.5 * (front[t] + pulse[t]))
        c0 = np.flatnonzero((v[:-1] > 0) & (v[1:] <= 0))
        if len(c0):
            c1 = c0[np.argmin(np.abs(c0 + i0 - a - t))]
            lines_in.append(kk)
            pos.append(c1 + v[c1] / (v[c1] - v[c1 + 1]) + i0 - a)
    per, jit = P * dt, float("nan")
    if len(pos) >= PULSES:
        q, pos = np.array(lines_in), np.array(pos)
        fit = np.polyfit(q, pos, 1)
        e = pos - np.polyval(fit, q)
        keep = np.abs(e) <= 3 * max(1.4826 * np.median(np.abs(e)), 0.1)
        if keep.sum() >= PULSES:
            fit = np.polyfit(q[keep], pos[keep], 1)
            jit = float(np.std(pos[keep] - np.polyval(fit, q[keep])) * dt)
        if abs(fit[0] * dt - per) < 0.3:
            per = float(fit[0] * dt)
    # the sync tip must be the lowest thing in the whole line: how much of the rest of it is as low?
    _, v, ok = fold(sgn * np.nan_to_num(pulse), per / dt, 1.0)
    prof = v.sum(1) / np.maximum(ok.sum(1), 1)
    span = float(prof.max() - prof[min(p0, len(prof) - 1)])
    away = np.abs((np.arange(len(prof)) - p0 + P / 2) % P - P / 2) * dt > 5.0
    # another pulse as good as this one elsewhere in the line means the true period is a fraction of this one
    q = np.minimum(np.arange(len(prof)), nph - 1)
    o = np.rint(P * np.arange(K)).astype(int)
    m = sgn * W[:, o].sum(1)[:, q] / np.maximum(H[o].sum(0)[q], 1)
    twin = np.where(away & (prof < prof[min(p0, len(prof) - 1)] + 0.35 * depth), np.minimum(m[0], m[1]), 0).max() / max(depth, 1e-9)
    low = float(np.mean(prof[away] < prof[min(p0, len(prof) - 1)] + 0.25 * depth))
    return dict(us=len(x) / fs * 1e6, z=float(depth / max(sd, 1e-9)), period=per, depth=float(depth), sign=int(sgn), lines=int(len(k)),
                found=int(found.sum()), jitter=jit, lower=low, twin=float(twin), share=float(depth / max(span, 1e-9)), phase_us=(p0 + a) * dt)


def judge_sync(s):
    """(verdict, reason, standard) for phase 6."""
    if s is None:
        return "NONE", f"too short: line sync needs {MIN_LINES} lines or more ({MIN_LINES * 64:.0f} us)", None
    if s["z"] < z_pass(s["us"]):
        return "FAIL", f"no line sync: z {s['z']:.1f}, needs {z_pass(s['us']):.1f}", None
    if not DEPTH[0] <= s["depth"] <= DEPTH[1]:
        return "FAIL", f"something repeats but is {s['depth']:.2f} MHz deep; sync is {DEPTH[0]}-{DEPTH[1]} MHz", None
    if s["found"] < 0.6 * s["lines"]:
        return "FAIL", f"only {s['found']} of {s['lines']} lines have the pulse", None
    if s["lower"] > 0.12:
        return "FAIL", f"{s['lower']:.0%} of the rest of the line is as low as the pulse: not sync, or the vertical interval (1 capture in 20: take more)", None
    if s["twin"] > 0.7:
        return "FAIL", f"several equal pulses a line: the vertical interval (1 capture in 20: take more), or a wrong sample rate in the sidecar", None
    if s["share"] < 0.15:
        return "FAIL", f"a smooth wave at about line rate, not a pulse ({s['share']:.0%} of its swing)", None
    name = min(PERIODS, key=lambda n: abs(PERIODS[n] - s["period"]))
    if abs(PERIODS[name] - s["period"]) > TOL_US:
        return "FAIL", f"pulses every {s['period']:.2f} us: neither PAL nor NTSC. Wrong sample rate in the sidecar?", None
    return "PASS", f"{name} line sync", name


def p_false(z, us):
    loc, sc = null_law(us)
    return float(-np.expm1(-np.exp(-(z - loc) / sc)))


def analyse(x, fs, off=None, adc_bits=None, centre_hz=5785e6, expect_hz=5785e6, shift=None):
    """Everything about one capture. off: list of VTX-off captures at the same gain. shift: where the VTX should lie
    from the tuned centre, Hz (default: expect_hz - centre_hz)."""
    shift = expect_hz - centre_hz if shift is None else shift
    r = dict(samples=len(x), ms=len(x) / fs * 1e3)
    dc = complex(x.mean())
    rms = float(np.sqrt(np.mean(np.abs(x - dc) ** 2)))
    peak = float(max(np.abs(x.real).max(), np.abs(x.imag).max()))
    full = 2.0 ** (adc_bits - 1) if adc_bits else 32768.0
    rail = max(np.mean(np.abs(v) >= full - 1.5) for v in (x.real, x.imag))
    # clipping below full scale: many samples exactly at the largest value seen
    stuck = max(np.mean(np.abs(v) >= np.abs(v).max() - 0.5) for v in (x.real, x.imag)) if peak > 20 else 0.0
    r.update(dc=(dc.real, dc.imag), rms=rms, peak=peak, clip=float(max(rail, stuck if stuck > 0.01 else 0)),
             dbfs=20 * np.log10(max(rms, 1e-9) / full))
    offs = [o - o.mean() for o in off] if off else []
    if offs:                                      # receiver's own DC, not the signal's mean
        dc = complex(np.mean([o.mean() for o in off]))
    full_x = x = x - dc
    r["fft"] = fft_blocks(x)
    r["shift_hz"] = shift
    # which side of the centre? A mirrored spectrum puts the VTX at -shift
    if abs(shift) > 3e6:
        f, p = psd(x, fs)
        pn = np.mean([psd(o, fs)[1] for o in offs], 0) if offs else 0 * p
        a, b = (max((p - pn)[np.abs(f - c) < 5e6].sum(), 1e-9) for c in (shift, -shift))
        r["mirror_db"] = float(10 * np.log10(b / a))
    fs_in = fs
    x, fs = band(x, fs_in, 9e6, shift)            # the 20 MHz channel round the VTX, from here on
    offs = [band(o, fs_in, 9e6, shift)[0] for o in offs]
    f, p = psd(x, fs)
    ch = np.abs(f) <= CHANNEL / 2
    r["power"] = float(p[ch].sum())
    ex = p
    if offs:
        pn = np.mean([psd(o, fs)[1] for o in offs], 0)
        each = np.array([psd(o, fs)[1][ch].sum() for o in offs])
        r["off_power"] = float(pn[ch].sum())
        r["rise"] = 10 * np.log10(r["power"] / max(r["off_power"], 1e-12))
        r["off_spread"] = float(np.ptp(10 * np.log10(each))) if len(each) > 1 else 0.0
        s = r["power"] / max(r["off_power"], 1e-12) - 1
        r["snr"] = 10 * np.log10(s) if s > 0 else -np.inf
        ex = np.clip(p - pn, 0, None)
    sm = np.convolve(ex, np.ones(5) / 5, "same")
    k = int(np.argmax(np.where(ch, sm, 0)))
    r["peak_hz"] = float(f[k])
    big = ch & (sm > sm[k] / 100)                 # within 20 dB of the peak
    r["centroid_hz"] = float((f * ex)[big].sum() / max(ex[big].sum(), 1e-12))
    r["width_hz"] = float(np.ptp(f[big]) + f[1] - f[0]) if big.any() else 0.0
    pw = np.mean(np.abs(x) ** 2)
    r["kurtosis"] = float(np.mean(np.abs(x) ** 4) / pw ** 2)
    noise = float(np.mean([np.mean(np.abs(o) ** 2) for o in offs])) if offs else 0.0
    r["coherence"] = coherence(x, fs, noise)
    # ---- phase 5
    if not offs:
        r["p5"] = ("NONE", "needs a VTX-off capture (--off) at the same locked gain")
    else:
        s = max(10 ** (r["snr"] / 10), 1e-3)
        k_fm = (s * s + 4 * s + 2) / (s + 1) ** 2
        tol = 0.6 * (2 - k_fm)
        err = r["centroid_hz"]
        need = max(3.0, 2 * r["off_spread"])
        if r["rise"] < need:
            v = ("FAIL", f"power rises {r['rise']:.1f} dB, needs {need:.1f}")
        elif r["coherence"] > 0.92 or r["width_hz"] < 1e6:
            v = ("FAIL", f"a bare carrier ({r['coherence']:.0%} of its power in one line): no video on it. Camera connected?")
        elif abs(err) > 4e6:
            v = ("FAIL", f"the signal is {err / 1e6:+.1f} MHz from where it should be")
        elif r["kurtosis"] > k_fm + tol:
            v = ("FAIL", f"power rises but the level is not steady (kurtosis {r['kurtosis']:.2f}, FM {k_fm:.2f}): wifi or a gain change, not an FM carrier")
        else:
            v = ("PASS", f"power +{r['rise']:.1f} dB, centred {err / 1e6:+.2f} MHz off, steady level")
        r["p5"] = v
    # ---- phase 6
    cen = r["centroid_hz"] if fs_in > 25e6 and abs(r["centroid_hz"]) < 8e6 else 0.0
    y, fy = band(full_x, fs_in, 9e6, shift + cen)
    r["sync"] = line_sync(y, fy)
    r["p6"] = judge_sync(r["sync"])
    if r["fft"][0]:
        no = ("FAIL", f"this is FFT output in {r['fft'][0]}-word blocks, not samples over time: wrong capture path (notes/3-capture.md)")
        r["p5"] = no if r["p5"][0] != "NONE" else r["p5"]
        r["p6"] = no
    return r


def rate_hint(x, fs, shift=0.0):
    """Is the sidecar's rate wrong by a round factor? Never used for a PASS."""
    out = []
    for fac in (0.25, 0.5, 2.0, 4.0):
        if len(x) / (fs * fac) < MIN_LINES * 64e-6:
            continue
        y, fy = band(x, fs * fac, 9e6, shift)
        v = judge_sync(line_sync(y, fy))
        if v[0] == "PASS":
            out.append(f"at {fs * fac / 1e6:g} MS/s this would be {v[2]} line sync")
    return out


def show(name, r):
    print(f"\n{name}: {r['samples']} samples, {r['ms']:.3f} ms")
    print(f"  level     rms {r['rms']:.1f} ({r['dbfs']:.1f} dBFS), peak {r['peak']:.0f}, DC {r['dc'][0]:+.1f} {r['dc'][1]:+.1f}j, "
          f"clipped {r['clip']:.2%}")
    if r["clip"] > 0.001:
        print("            WARNING: clipping. Lower the gain or move the VTX away.")
    if r["rms"] < 4:
        print("            WARNING: only a few ADC steps of signal. Raise the gain, or check the bit layout.")
    if abs(complex(*r["dc"])) > r["rms"]:
        print("            WARNING: DC is larger than the signal: check the number format (--format offset?).")
    if "snr" in r:
        print(f"  power     {10 * np.log10(r['power']):.1f} dB on, {10 * np.log10(r['off_power']):.1f} dB off: "
              f"rise {r['rise']:.1f} dB, full-channel SNR {r['snr']:.1f} dB")
    print(f"  spectrum  (VTX expected at {r['shift_hz'] / 1e6:+.1f} MHz, figures from there) peak {r['peak_hz'] / 1e6:+.2f} MHz, middle {r['centroid_hz'] / 1e6:+.2f} MHz, {r['width_hz'] / 1e6:.1f} MHz wide at -20 dB; "
          f"kurtosis {r['kurtosis']:.2f} (1 FM, 2 noise), one-line share {r['coherence']:.2f}")
    s = r["sync"]
    if s:
        print(f"  line sync period {s['period']:.3f} us, z {s['z']:.1f}, false-alarm chance {p_false(s['z'], s['us']):.1e}, depth {s['depth']:.2f} MHz, "
              f"{s['found']}/{s['lines']} lines, jitter {s['jitter']:.2f} us, tip at the {'low' if s['sign'] > 0 else 'high'} end")
        if r["p6"][0] == "PASS" and s["sign"] < 0:
            print("            Sync is usually at the low end: I/Q may be swapped or Q's sign wrong (it decodes either way).")
    if r["fft"][0]:
        print(f"  FFT CHECK power repeats every {r['fft'][0]} words: {r['fft'][1]:.0%} uneven, {r['fft'][2]:.0f} times chance. NOT time-domain IQ")
    else:
        print("  FFT check no 64/128/256-word blocks: time-domain samples")
    if r.get("mirror_db", -99) > 6:
        print(f"            WARNING: the signal is at {-r['shift_hz'] / 1e6:+.0f} MHz, not {r['shift_hz'] / 1e6:+.0f}: mirrored spectrum. "
              "Unpack again with the other Q sign (--no-conj).")
    print(f"  PHASE 5: {r['p5'][0]}  {r['p5'][1]}")
    print(f"  PHASE 6: {r['p6'][0]}  {r['p6'][1]}")


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("on", nargs="+")
    a.add_argument("--off", nargs="+", default=[], help="VTX-off captures at the same gain")
    a.add_argument("--fs", type=float, help="Hz (default: the sidecar's, else 40e6)")
    a.add_argument("--expect", type=float, default=5785e6, help="VTX frequency, Hz")
    a.add_argument("--shift", type=float, help="VTX frequency minus tuned centre, Hz (default: --expect minus the sidecar's centre_hz)")
    a.add_argument("--json", action="store_true")
    p = a.parse_args()
    off = [load(o) for o in p.off]
    res = []
    for name in p.on:
        x, side = load(name)
        fs = p.fs or side.get("sample_rate", 40e6)
        for o, (_, so) in zip(p.off, off):
            if not p.fs and so.get("sample_rate", fs) != fs:
                sys.exit(f"{o}: a different sample rate from {name}")
        if len(x) < 512:
            sys.exit(f"{name}: only {len(x)} samples")
        r = analyse(x, fs, [o for o, _ in off], side.get("adc_bits"), side.get("centre_hz", p.expect), p.expect, p.shift)
        r["file"] = name
        res.append(r)
        if not p.json:
            show(name, r)
            if r["p6"][0] == "FAIL" and not r["fft"][0]:
                for h in rate_hint(x - x.mean(), fs, r["shift_hz"]):
                    print("            HINT: " + h + ". Check the capture rate.")
    if p.json:
        print(json.dumps(res, indent=1, default=float))
    elif len(res) > 1:
        print(f"\n{len(res)} captures:")
        for ph in ("p5", "p6"):
            n = [r[ph][0] for r in res]
            print(f"  phase {ph[1]}: {n.count('PASS')} PASS, {n.count('FAIL')} FAIL, {n.count('NONE')} not judged")
        if off:
            print(f"  mean full-channel SNR {10 * np.log10(np.mean([10 ** (r['snr'] / 10) for r in res])):.1f} dB")
    v = [r[ph][0] for r in res for ph in ("p5", "p6")]
    sys.exit(1 if "FAIL" in v else 0 if "PASS" in v else 2)


if __name__ == "__main__":
    main()
