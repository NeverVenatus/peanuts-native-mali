#!/usr/bin/env python3
"""Offline model of the GPU BCn -> RGBA8 -> ASTC 4x4 encoder (dm/gfx/vk_android/astc_spv/astc_4x4.comp) for blocks WITH alpha.

Why: the Chimera's neck and mane (Dragon's Dogma, BC1 punch-through / BC3 hair cards) showed holes with DM_VK_MALI_TEX_OUTPUT=1. This script mirrors the shader's maths
in Python, decodes the blocks with an independent ASTC decoder (texture2ddecoder) and compares:
  legacy   the shipped encoder: ONE weight plane shared by RGB and alpha, a bounding-box diagonal for the endpoints
  dual     alpha in its own weight plane (CCS 3, block mode 0x442, as valhall-native's bc_to_astc.comp) and a principal-axis colour line
  opaque   a block without alpha (the legacy single plane, 16 weights) next to the same two endpoint rules
Needs numpy and texture2ddecoder (pip install --target <dir> numpy texture2ddecoder; PYTHONPATH=<dir>). No GPU, no game data: synthetic BC1/BC3-shaped blocks
(a colour line c0..c1 from 565 endpoints, punch-through or 8-level alpha) with a fixed seed. Run: python dm/tools/astc_alpha_model.py [--blocks N] [--emit-unq]
"""
import argparse, random, re, sys
from pathlib import Path

try:
    import numpy as np
    import texture2ddecoder as t2d
except ImportError as e:   # pragma: no cover
    sys.exit("astc_alpha_model: %s (pip install numpy texture2ddecoder)" % e)

SHADER = Path(__file__).resolve().parents[1] / "gfx" / "vk_android" / "astc_spv" / "astc_4x4.comp"
SRC = SHADER.read_text(encoding="utf-8")


def table(name):
    m = re.search(name + r"\[\d+\]\s*=\s*uint\[\d+\]\((.*?)\);", SRC, re.S)
    return [int(x[:-1]) for x in re.findall(r"\d+u", m.group(1))]


TRIT, UNSC = table("packed_trit_data"), table("packed_unscrambler_data")


def pack_block(blk, off, value, count):
    mask = (1 << count) - 1
    return blk | ((value & mask) << off), off + count


def encode_trits(blk, off, numbers, bits):
    count = len(numbers)
    mask = (1 << bits) - 1
    for i in range(0, count, 5):
        group = [numbers[i + j] if i + j < count else 0 for j in range(5)]
        m = [g & mask for g in group]
        t = [g >> bits for g in group]
        idx = t[4] * 81 + t[3] * 27 + t[2] * 9 + t[1] * 3 + t[0]
        ph = TRIT[idx]
        for val, n in ((m[0], bits), (ph & 3, 2), (m[1], bits), ((ph >> 2) & 3, 2), (m[2], bits), ((ph >> 4) & 1, 1), (m[3], bits), ((ph >> 5) & 3, 2), (m[4], bits), ((ph >> 7) & 1, 1)):
            blk, off = pack_block(blk, off, val, n)
    return blk, off


def rev(value, nbits):
    return int(format(value, "0%db" % nbits)[::-1], 2)


def quant(raw, emax):
    scaled = ((emax << 16) + 127) // 255
    return min(max((raw * scaled + 32768) >> 16, 0), emax)


def legacy_block(px):
    """The shipped shader: bounding box min/max per channel, one diagonal weight (16 levels), CEM 12 (alpha) or 8, QUANT_48 / QUANT_192 endpoints."""
    px = np.asarray(px, np.float32)
    lo, hi = px.min(0).astype(np.int64), px.max(0).astype(np.int64)
    use_a = bool((px[:, 3] < 255).any())
    d = (hi - lo).astype(np.float32) / 255.0
    l2 = float(d @ d)
    blk, w = 0, []
    for p in px:
        if l2 >= 1e-6:
            t = float(np.clip(((p - lo) / 255.0) @ d / l2, 0, 1))
            wu = int(np.clip(np.round(t * 255.0), 0, 255))
        else:
            wu = 0
        wmax_s = ((15 << 16) + 127) // 255
        w.append(min(max((wu * wmax_s + 32768) >> 16, 0), 15))
    wb = 0
    for i, q in enumerate(w):
        wb |= rev(q, 4) << (124 - 4 * i)
    cem = 12 if use_a else 8
    blk = 0x242 | (cem << 13)
    n, bits, emax, uo = (8, 4, 47, 0) if use_a else (6, 6, 191, 48)
    q = [UNSC[quant(int((lo if i % 2 == 0 else hi)[i >> 1]), emax) + uo] for i in range(n)]
    blk, _ = encode_trits(blk, 17, q, bits)
    return blk | wb


UNQ = None


def unq_table():
    # The unquantized 0..255 value of each of the 48 trit + 4-bit levels (index order of UNSC[0..47]): what the independent decoder makes of a block whose eight endpoint
    # values are all that level (weight 0 = the first endpoint, no blue contraction on equal sums)
    global UNQ
    if UNQ is None:
        UNQ = []
        for q in range(48):
            blk = 0x442 | (12 << 13)
            blk, _ = encode_trits(blk, 17, [UNSC[q]] * 8, 4)
            UNQ.append(int(decode(blk | (3 << 62))[0][0]))
    return UNQ


def dual_block(px):
    """Alpha in its own weight plane: RGB endpoints on the principal axis (2-bit weights), alpha min..max (2-bit weights), CCS 3, block mode 0x442."""
    P = np.asarray(px, np.float32)
    rgb, a = P[:, :3], P[:, 3]
    vis = a > 0.0   # the colour of a fully transparent texel is never seen (BC1 punch-through stores black): it takes no part in the colour line
    if not vis.any():
        vis = np.ones(16, bool)
    mean = rgb[vis].mean(0)
    dv = rgb - mean
    dvv = dv[vis]
    axis = dvv[int(np.argmax((dvv * dvv).sum(1)))].copy()
    if float(axis @ axis) < 1e-6:
        axis = np.array([1, 1, 1], np.float32)
    for _ in range(2):
        axis = (dvv * (dvv @ axis)[:, None]).sum(0)
        n = float(np.linalg.norm(axis))
        axis = axis / n if n > 1e-4 else np.array([0.57735, 0.57735, 0.57735], np.float32)
    t = dv @ axis
    tmin, tmax = float(t[vis].min()), float(t[vis].max())
    e0 = np.clip(mean + tmin * axis, 0, 255)
    e1 = np.clip(mean + tmax * axis, 0, 255)
    span = tmax - tmin
    wrgb = [int(np.clip(np.round((x - tmin) * 3.0 / span), 0, 3)) if span > 1e-4 else 0 for x in t]   # a transparent texel: clamped, whatever it lands on
    amin, amax = int(a.min()), int(a.max())
    aspan = amax - amin
    wa = [((int(v) - amin) * 3 + (aspan >> 1)) // aspan if aspan else 0 for v in a]
    q0 = [quant(int(round(c)), 47) for c in e0]
    q1 = [quant(int(round(c)), 47) for c in e1]
    u = unq_table()
    if sum(u[i] for i in q1) < sum(u[i] for i in q0):   # blue contraction would be taken: swap, weights mirrored
        q0, q1 = q1, q0
        wrgb = [3 - x for x in wrgb]
    qa0, qa1 = quant(amin, 47), quant(amax, 47)
    vals = [q0[0], q1[0], q0[1], q1[1], q0[2], q1[2], qa0, qa1]
    blk = 0x442 | (12 << 13)
    blk, _ = encode_trits(blk, 17, [UNSC[v] for v in vals], 4)
    blk |= 3 << 62
    ws = 0
    for i in range(16):
        ws |= ((wrgb[i] & 3) | ((wa[i] & 3) << 2)) << (4 * i)
    lo32 = rev(ws & 0xFFFFFFFF, 32)
    hi32 = rev(ws >> 32, 32)
    return blk | (hi32 << 64) | (lo32 << 96)


def decode(blk):
    data = int(blk).to_bytes(16, "little")
    out = t2d.decode_astc(data, 4, 4, 4, 4)   # BGRA
    a = np.frombuffer(out, np.uint8).reshape(16, 4)
    return a[:, [2, 1, 0, 3]].astype(np.float32)


def synth(rng, kind):
    """16 RGBA pixels shaped as a decoded BC1 punch-through ('bc1a'), BC3 ('bc3') or opaque BC1 ('bc1') block."""
    def c565():
        r, g, b = rng.randrange(32), rng.randrange(64), rng.randrange(32)
        return np.array([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], np.float32)
    c0, c1 = c565(), c565()
    if rng.random() < 0.5:   # hair/foliage: anti-correlated channels along the colour line are common
        c1 = np.array([c1[0], 255 - c0[1] if rng.random() < 0.5 else c1[1], c1[2]], np.float32)
    pal = [c0, c1, (2 * c0 + c1) / 3, (c0 + 2 * c1) / 3]
    pal3 = [c0, c1, (c0 + c1) / 2, np.zeros(3, np.float32)]
    px = []
    a0, a1 = rng.randrange(256), rng.randrange(256)
    apal = [a0, a1] + [((8 - i) * a0 + (i - 1) * a1) // 7 for i in range(2, 8)] if a0 > a1 else [a0, a1] + [((6 - i) * a0 + (i - 1) * a1) // 5 for i in range(2, 6)] + [0, 255]
    for _ in range(16):
        if kind == "bc1a":
            code = rng.randrange(4)
            px.append(list(pal3[code]) + [0 if code == 3 else 255])
        elif kind == "bc3":
            px.append(list(pal[rng.randrange(4)]) + [apal[rng.randrange(8)]])
        else:
            px.append(list(pal[rng.randrange(4)]) + [255])
    return np.round(np.array(px, np.float32))


def metrics(ref, dec):
    d = ref - dec
    vis = ref[:, 3] > 0
    rgb = float(np.sqrt((d[vis][:, :3] ** 2).mean())) if vis.any() else 0.0   # the colour of a fully transparent texel is not seen
    al = float(np.abs(d[:, 3]).mean())
    # transparency holes: opaque source pixels (a == 255) that decode below 200
    holes = int(((ref[:, 3] == 255) & (dec[:, 3] < 200)).sum())
    return rgb, al, holes


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--blocks", type=int, default=400)
    ap.add_argument("--emit-unq", action="store_true", help="print the 48 unquantized levels as a GLSL array (for astc_4x4.comp)")
    args = ap.parse_args()
    u = unq_table()
    ok = u[0] == 0 and u[47] == 255 and all(u[i] < u[i + 1] for i in range(47))   # the 48 levels (UNSC order) must rise from 0 to 255
    print("48-level unquantization (from the independent decoder) is monotonic 0..255:", "yes" if ok else "NO: the packing tables disagree with the decoder")
    if args.emit_unq:
        print("const uint unq48[48] = uint[48](" + ", ".join("%du" % x for x in unq_table()) + ");")
    rng = random.Random(1234)
    for kind in ("bc1a", "bc3", "bc1"):
        acc = {"legacy": [0.0, 0.0, 0], "dual": [0.0, 0.0, 0]}
        n = args.blocks
        for _ in range(n):
            px = synth(rng, kind)
            if kind == "bc1" or (px[:, 3] == 255).all():
                encs = {"legacy": legacy_block(px)}
                if kind == "bc1":
                    encs["dual"] = legacy_block(px)   # an opaque block never takes the dual path
            else:
                encs = {"legacy": legacy_block(px), "dual": dual_block(px)}
            for k, b in encs.items():
                r, a, h = metrics(px, decode(b))
                acc[k][0] += r; acc[k][1] += a; acc[k][2] += h
        print("%-5s  legacy: rgb rms %.2f  alpha mae %.2f  holes %4d | dual: rgb rms %.2f  alpha mae %.2f  holes %4d  (%d blocks)" % (
            kind, acc["legacy"][0] / n, acc["legacy"][1] / n, acc["legacy"][2], acc["dual"][0] / n, acc["dual"][1] / n, acc["dual"][2], n))


if __name__ == "__main__":
    main()
