#!/usr/bin/env python3
"""Raw 32-bit chip words -> .cs16 + .json. The word format is still being reverse engineered, so all of it is an option.

    unpack.py RAW OUT.cs16                          default: 12-bit signed I in bits 11:0, Q in 27:16, Q negated, 40 MS/s
    unpack.py RAW OUT.cs16 --bits 16 --fs 20e6             (BCM43455 of the Pi 5)
    unpack.py RAW --inspect                         what each of the 32 bits does, and each known layout tried in turn

A mirrored spectrum (wrong Q sign or I/Q swapped) still decodes: only the frequency axis and the sync polarity flip.
Find the right sign by moving the channel, not from the picture: see notes/6-analysis.md.
"""
import argparse, json, os, sys
import numpy as np
from synth import write_cs16

FORMATS = {"twos": 0, "offset": 1, "signmag": 2}
LAYOUTS = [(16, 0, 16), (14, 0, 16), (13, 0, 16), (12, 0, 16), (12, 4, 20), (12, 0, 12), (11, 0, 11), (10, 0, 10),
           (10, 0, 16), (10, 6, 22), (14, 2, 18), (14, 0, 14), (13, 0, 13), (15, 0, 15), (8, 0, 8)]  # bits, I lsb, Q lsb


def field(w, lsb, bits, fmt="twos"):
    v = ((w >> np.uint32(lsb)) & np.uint32((1 << bits) - 1)).astype(np.int32)
    half = 1 << (bits - 1)
    if fmt == "twos":
        return np.where(v >= half, v - 2 * half, v)
    if fmt == "offset":
        return v - half
    return np.where(v & half, -(v & (half - 1)), v & (half - 1))   # sign and magnitude


def words(path, big=False, skip=0, count=None):
    b = np.fromfile(path, np.uint8, offset=skip * 4)
    b = b[: len(b) // 4 * 4]
    return b.view(">u4" if big else "<u4").astype(np.uint32)[:count]


def unpack(w, bits=16, i_lsb=0, q_lsb=16, fmt="twos", conj=True, swap=False, neg_i=False):
    i, q = field(w, i_lsb, bits, fmt), field(w, q_lsb, bits, fmt)
    if swap:
        i, q = q, i
    return ((-i if neg_i else i) + 1j * (-q if conj else q)).astype(np.complex64)


def spare_bits(w, bits, lsb):
    """What the bits above a field, up to its 16-bit half's end, hold."""
    top = 16 if lsb < 16 else 32
    n = top - lsb - bits
    if n <= 0:
        return "none"
    v = field(w, lsb + bits, n, "offset") + (1 << (n - 1))
    if v.min() == v.max():
        return "constant"
    sign = ((w >> np.uint32(lsb + bits - 1)) & 1).astype(int) * ((1 << n) - 1)
    return "sign copies" if np.array_equal(v, sign) else "DATA"


def inspect(w, fs):
    import analyse
    print(f"{len(w)} words; first: " + " ".join(f"{v:08x}" for v in w[:8]))
    rep = np.mean(w[1:] == w[:-1])
    print(f"zero words {np.mean(w == 0):.1%}, repeats of the word before {rep:.1%}, distinct {len(np.unique(w))}")
    print("bit: share of ones / how often it changes / agreement with the bit above (1.00 = sign extension)")
    b = ((w[:, None] >> np.arange(32, dtype=np.uint32)) & 1).astype(np.int8)
    for k in range(31, -1, -1):
        ag = f"{np.mean(b[:, k] == b[:, k + 1]):.2f}" if k < 31 else "  - "
        note = "  constant" if b[:, k].min() == b[:, k].max() else ""
        print(f"  {k:2d}  {b[:, k].mean():.2f}  {np.mean(np.diff(b[:, k]) != 0):.2f}  {ag}{note}")
    print("layouts (roughness: 1.4 = white noise, lower = smooth samples; envelope kurtosis: 1 = FM, 2 = noise):")
    for n, cv, over in [analyse.fft_blocks(unpack(w, 12) - unpack(w, 12).mean())]:
        print("  (as 12-bit halves) " + (f"FFT OUTPUT in {n}-word blocks, {over:.0f} times chance" if n else "no FFT block pattern"))
    rows = []
    for bits, il, ql in LAYOUTS:
        for fmt in FORMATS:
            x = unpack(w, bits, il, ql, fmt)
            x = x - x.mean()
            p = np.mean(np.abs(x) ** 2)
            if p == 0:
                continue
            rough = np.sqrt(np.mean(np.abs(np.diff(x)) ** 2) / p)
            kur = np.mean(np.abs(x) ** 4) / p ** 2
            s = analyse.line_sync(x, fs)
            z = s["z"] if s else float("nan")
            split = np.median(np.abs(x.real)) > 0.85 * np.abs(x.real).max()   # two far-apart heaps: wrong sign format
            rows.append((split, rough, f"  --bits {bits:2d} --i-lsb {il:2d} --q-lsb {ql:2d} --format {fmt:7s} rms {np.sqrt(p):8.1f} "
                              f"({20 * np.log10(np.sqrt(p) / 2 ** (bits - 1)):6.1f} dBFS)  roughness {rough:.2f}  kurtosis {kur:.2f}  sync z {z:.1f}" + ("  WRONG FORMAT: values in two heaps" if split else "")))
    for *_, r in sorted(rows, key=lambda r: r[:2])[:14]:
        print(r)
    print("Layouts of the same samples score alike; smoothest first; prefer one whose unused bits are constant or sign copies.")


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("raw")
    a.add_argument("out", nargs="?")
    a.add_argument("--inspect", action="store_true")
    a.add_argument("--bits", type=int, default=12, help="width of I and of Q")
    a.add_argument("--i-lsb", type=int, default=0)
    a.add_argument("--q-lsb", type=int, default=16)
    a.add_argument("--format", default="twos", choices=list(FORMATS))
    a.add_argument("--no-conj", action="store_true", help="keep Q's sign (default negates it, as the BCM43455 needs)")
    a.add_argument("--swap", action="store_true", help="exchange I and Q")
    a.add_argument("--neg-i", action="store_true")
    a.add_argument("--big-endian", action="store_true")
    a.add_argument("--skip", type=int, default=0, help="words to leave out at the start")
    a.add_argument("--count", type=int, help="words to use")
    a.add_argument("--rotate", type=int, default=0, help="index of the oldest word, if the ring was read from its base")
    a.add_argument("--fs", type=float, default=40e6)
    a.add_argument("--centre", type=float, default=5785e6, help="tuned centre: 5785e6 (0xD09D), 5795e6 (0xD89F), 5775e6 (0xE29B)")
    p = a.parse_args()
    if p.bits < 2 or p.bits > 16 or max(p.i_lsb, p.q_lsb) + p.bits > 32 or min(p.i_lsb, p.q_lsb) < 0:
        a.error("fields must lie inside the 32-bit word, 2 to 16 bits wide")
    w = np.roll(words(p.raw, p.big_endian, p.skip, p.count), -p.rotate)
    if not len(w):
        sys.exit("no words in " + p.raw)
    if p.inspect:
        return inspect(w, p.fs)
    if not p.out:
        a.error("OUT.cs16 is needed")
    for nm, lsb in (("I", p.i_lsb), ("Q", p.q_lsb)):
        if abs(p.i_lsb - p.q_lsb) == 16 and spare_bits(w, p.bits, lsb) == "DATA":
            print(f"WARNING: the bits above {nm} are neither constant nor sign copies: the field may be wider than {p.bits} bits. Try --inspect.")
    x = unpack(w, p.bits, p.i_lsb, p.q_lsb, p.format, not p.no_conj, p.swap, p.neg_i)
    write_cs16(p.out, x, p.fs, p.centre, p.bits, source=os.path.basename(p.raw), layout=dict(
        bits=p.bits, i_lsb=p.i_lsb, q_lsb=p.q_lsb, format=p.format, conj=not p.no_conj, swap=p.swap, neg_i=p.neg_i,
        big_endian=p.big_endian, skip=p.skip, rotate=p.rotate))
    print(f"{p.out}: {len(x)} samples, {len(x) / p.fs * 1e3:.3f} ms at {p.fs / 1e6:g} MS/s")


if __name__ == "__main__":
    main()
