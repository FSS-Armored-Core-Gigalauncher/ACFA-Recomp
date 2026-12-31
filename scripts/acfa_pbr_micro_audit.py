#!/usr/bin/env python3
"""AC:FA PBR Micro-Statistics, sRGB-Normal QA & 17-Quantile Roughness Calibration Tool.

Zero-dependency pure Python stdlib implementation adapting MapSynth's quantitative
surface methodology (`micro_stats.rs`, `ab.rs`, `calib.rs`) for AC:FA's synthetic and
neural normal (BC5) and specular/roughness (BC3) caches:
  - Decodes AC:FA packed caches (`acfa_normals.idx/.dat`, `acfa_speculars.idx/.dat`),
    dumped DDS files (`out/acfa_unbumped_dump/*_synth_n.dds`), loose `.dds` overrides,
    and Netpbm `.pgm`/`.ppm` (or PNG/JPG when Pillow is installed).
  - Computes slope moments (mean, std, skew, raw Pearson kurtosis), mean tilt (deg),
    8-band octave slope energy (dB), 16-bin sin(tilt)-weighted azimuth & 8-bin tilt
    histograms, and Minkowski functionals (V, S, Euler chi) via periodic 2D radix-2
    FFT Frankot-Chellappa height integration.
  - Detects sRGB-encoded normal map bias (|mean_nx| > 0.18 or |mean_ny| > 0.18).
  - Fits MapSynth-format 17-quantile monotone roughness transfer curves
    (`roughness_curve.calib`, 34 floats) consumed directly by `AcfaNeuralSpecRefiner`.
"""

from __future__ import annotations

import argparse
import cmath
import math
import random
import struct
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import List, Optional, Sequence, Tuple

MINKOWSKI_THRESHOLDS = (0.15, 0.30, 0.50, 0.70, 0.85)
MIN_NZ = 0.05


# ---------------------------------------------------------------------------
# Pure-Stdlib BC4 / BC5 / BC3 Decoders (Mip 0)
# ---------------------------------------------------------------------------

def _decode_bc4_block(data: bytes, offset: int) -> List[float]:
    e0_u = data[offset]
    e1_u = data[offset + 1]
    e0 = e0_u / 255.0
    e1 = e1_u / 255.0
    if e0_u > e1_u:
        pal = [
            e0,
            e1,
            (6.0 * e0 + 1.0 * e1) / 7.0,
            (5.0 * e0 + 2.0 * e1) / 7.0,
            (4.0 * e0 + 3.0 * e1) / 7.0,
            (3.0 * e0 + 4.0 * e1) / 7.0,
            (2.0 * e0 + 5.0 * e1) / 7.0,
            (1.0 * e0 + 6.0 * e1) / 7.0,
        ]
    else:
        pal = [
            e0,
            e1,
            (4.0 * e0 + 1.0 * e1) / 5.0,
            (3.0 * e0 + 2.0 * e1) / 5.0,
            (2.0 * e0 + 3.0 * e1) / 5.0,
            (1.0 * e0 + 4.0 * e1) / 5.0,
            0.0,
            1.0,
        ]
    bits = int.from_bytes(data[offset + 2 : offset + 8], "little")
    return [pal[(bits >> (3 * i)) & 7] for i in range(16)]


def decode_bc5_mip0(data: bytes, w: int, h: int) -> Tuple[List[float], List[float]]:
    """Decode BC5_UNORM mip0 into flat row-major (nx, ny) float lists in [-1, 1]."""
    bx = (w + 3) >> 2
    by = (h + 3) >> 2
    need = bx * by * 16
    if len(data) < need:
        raise ValueError(f"BC5 buffer too small: {len(data)} < {need}")
    nx = [0.0] * (w * h)
    ny = [0.0] * (w * h)
    off = 0
    for gy in range(by):
        y_base = gy * 4
        for gx in range(bx):
            x_base = gx * 4
            xs = _decode_bc4_block(data, off)
            ys = _decode_bc4_block(data, off + 8)
            off += 16
            for ly in range(4):
                py = y_base + ly
                if py >= h:
                    break
                row_off = py * w
                bi = ly * 4
                for lx in range(4):
                    px = x_base + lx
                    if px >= w:
                        break
                    nx[row_off + px] = xs[bi + lx] * 2.0 - 1.0
                    ny[row_off + px] = ys[bi + lx] * 2.0 - 1.0
    return nx, ny


def decode_bc3_mip0(data: bytes, w: int, h: int) -> Tuple[List[float], List[float]]:
    """Decode BC3_UNORM mip0 into flat (f0_luma, rough_alpha) float lists in [0, 1]."""
    bx = (w + 3) >> 2
    by = (h + 3) >> 2
    need = bx * by * 16
    if len(data) < need:
        raise ValueError(f"BC3 buffer too small: {len(data)} < {need}")
    f0_luma = [0.0] * (w * h)
    alpha = [0.0] * (w * h)
    off = 0
    for gy in range(by):
        y_base = gy * 4
        for gx in range(bx):
            x_base = gx * 4
            a_blk = _decode_bc4_block(data, off)
            c0, c1, idx_u32 = struct.unpack_from("<HHI", data, off + 8)
            off += 16

            r0 = ((c0 >> 11) & 31) / 31.0
            g0 = ((c0 >> 5) & 63) / 63.0
            b0 = (c0 & 31) / 31.0
            r1 = ((c1 >> 11) & 31) / 31.0
            g1 = ((c1 >> 5) & 63) / 63.0
            b1 = (c1 & 31) / 31.0
            l0 = 0.2126 * r0 + 0.7152 * g0 + 0.0722 * b0
            l1 = 0.2126 * r1 + 0.7152 * g1 + 0.0722 * b1
            if c0 > c1:
                lpal = (l0, l1, (2.0 * l0 + l1) / 3.0, (l0 + 2.0 * l1) / 3.0)
            else:
                lpal = (l0, l1, 0.5 * (l0 + l1), 0.0)

            for ly in range(4):
                py = y_base + ly
                if py >= h:
                    break
                row_off = py * w
                bi = ly * 4
                for lx in range(4):
                    px = x_base + lx
                    if px >= w:
                        break
                    j = bi + lx
                    f0_luma[row_off + px] = lpal[(idx_u32 >> (2 * j)) & 3]
                    alpha[row_off + px] = a_blk[j]
    return f0_luma, alpha


def load_dds_normal_or_spec(path: Path) -> Tuple[str, int, int, Tuple[List[float], List[float]]]:
    """Load BC5, BC3, or uncompressed RGBA8 DDS."""
    raw = path.read_bytes()
    if len(raw) < 128 or raw[:4] != b"DDS ":
        raise ValueError(f"Not a valid DDS file: {path}")
    h, w = struct.unpack_from("<II", raw, 12)
    pf_flags, fourcc, rgb_bits = struct.unpack_from("<III", raw, 80)
    offset = 128
    dxgi_fmt = 0
    if (pf_flags & 0x4) != 0 and fourcc == 0x30315844:  # DX10
        dxgi_fmt = struct.unpack_from("<I", raw, 128)[0]
        offset = 148

    if fourcc in (0x32495441, 0x55354342) or dxgi_fmt in (82, 83):  # BC5
        return "normal", w, h, decode_bc5_mip0(raw[offset:], w, h)
    if fourcc == 0x35545844 or dxgi_fmt in (76, 77, 78):  # BC3
        return "spec", w, h, decode_bc3_mip0(raw[offset:], w, h)
    if ((pf_flags & 0x40) != 0 and rgb_bits == 32) or dxgi_fmt in (28, 29, 87, 91):
        n = w * h
        c0 = [0.0] * n
        c1 = [0.0] * n
        for i in range(n):
            p = offset + i * 4
            c0[i] = raw[p] / 255.0 * 2.0 - 1.0
            c1[i] = raw[p + 1] / 255.0 * 2.0 - 1.0
        return "normal", w, h, (c0, c1)
    raise ValueError(f"Unsupported DDS format (fourcc=0x{fourcc:08X}, dxgi={dxgi_fmt}): {path}")


def _load_netpbm(path: Path) -> Tuple[int, int, int, List[float]]:
    raw = path.read_bytes()
    idx = 0
    tokens: List[bytes] = []
    n_bytes = len(raw)
    while len(tokens) < 4 and idx < n_bytes:
        while idx < n_bytes and raw[idx] in (9, 10, 13, 32):
            idx += 1
        if idx < n_bytes and raw[idx] == 35:  # '#'
            while idx < n_bytes and raw[idx] != 10:
                idx += 1
            continue
        start = idx
        while idx < n_bytes and raw[idx] not in (9, 10, 13, 32, 35):
            idx += 1
        if idx > start:
            tokens.append(raw[start:idx])
    magic = tokens[0].decode("ascii")
    w, h, maxval = int(tokens[1]), int(tokens[2]), int(tokens[3])
    idx += 1  # single whitespace byte after maxval
    ch = 3 if magic == "P6" else 1
    if maxval > 255:
        fmt = f">{w * h * ch}H"
        vals = [v / float(maxval) for v in struct.unpack_from(fmt, raw, idx)]
    else:
        vals = [b / float(maxval) for b in raw[idx : idx + w * h * ch]]
    return w, h, ch, vals


def load_normal_file(path: Path) -> Tuple[int, int, List[float], List[float]]:
    ext = path.suffix.lower()
    if ext == ".dds":
        kind, w, h, pair = load_dds_normal_or_spec(path)
        if kind != "normal":
            raise ValueError(f"Expected normal DDS, got {kind}: {path}")
        return w, h, pair[0], pair[1]
    if ext == ".ppm":
        w, h, ch, vals = _load_netpbm(path)
        if ch != 3:
            raise ValueError(f"Expected RGB P6 PPM: {path}")
        nx = [vals[i * 3] * 2.0 - 1.0 for i in range(w * h)]
        ny = [vals[i * 3 + 1] * 2.0 - 1.0 for i in range(w * h)]
        return w, h, nx, ny
    try:
        from PIL import Image
    except ImportError as exc:
        raise RuntimeError(
            f"Reading {ext} requires Pillow (`pip install pillow`) or convert to .dds/.ppm."
        ) from exc
    im = Image.open(path).convert("RGB")
    w, h = im.size
    data = im.tobytes()
    nx = [data[i * 3] / 255.0 * 2.0 - 1.0 for i in range(w * h)]
    ny = [data[i * 3 + 1] / 255.0 * 2.0 - 1.0 for i in range(w * h)]
    return w, h, nx, ny


def load_roughness_file(path: Path) -> List[float]:
    ext = path.suffix.lower()
    if ext == ".dds":
        kind, _, _, pair = load_dds_normal_or_spec(path)
        return pair[1] if kind == "spec" else [(v * 0.5 + 0.5) for v in pair[0]]
    if ext in (".pgm", ".ppm"):
        w, h, ch, vals = _load_netpbm(path)
        return vals if ch == 1 else [vals[i * 3] for i in range(w * h)]
    try:
        from PIL import Image
    except ImportError as exc:
        raise RuntimeError(
            f"Reading {ext} requires Pillow (`pip install pillow`) or convert to .dds/.pgm."
        ) from exc
    im = Image.open(path).convert("L")
    return [b / 255.0 for b in im.tobytes()]


# ---------------------------------------------------------------------------
# AC:FA Packed Disk Cache Reader (`acfa_normals.idx/.dat` & `acfa_speculars.idx/.dat`)
# ---------------------------------------------------------------------------

def read_acfa_cache(idx_path: Path, limit: int = 0) -> Tuple[str, int, List[dict]]:
    dat_path = idx_path.with_suffix(".dat")
    idx_bytes = idx_path.read_bytes()
    if len(idx_bytes) < 32:
        raise ValueError(f"Index file too small: {idx_path}")
    magic, _, gen_ver, entry_count, _, _ = struct.unpack_from("<IIIIQQ", idx_bytes, 0)
    if magic == 0x494D4E41:  # 'ANMI'
        kind = "normal"
    elif magic == 0x49505341:  # 'ASPI'
        kind = "spec"
    else:
        raise ValueError(f"Unknown cache magic 0x{magic:08X} in {idx_path}")

    entries = []
    count = entry_count if limit <= 0 else min(entry_count, limit)
    with dat_path.open("rb") as dat_f:
        for i in range(count):
            off = 32 + i * 40
            if kind == "normal":
                h_hash, dat_off, _, _, w, h, mips, tier, flags, _, micro_var, _ = (
                    struct.unpack_from("<QQIIHHBBBBfI", idx_bytes, off)
                )
            else:
                h_hash, dat_off, _, _, w, h, mips, tier, flags, _, _, _ = (
                    struct.unpack_from("<QQIIHHBBBBII", idx_bytes, off)
                )
                micro_var = 0.0
            dat_f.seek(dat_off)
            mip0_bytes = ((w + 3) >> 2) * ((h + 3) >> 2) * 16
            entries.append(
                {
                    "hash": h_hash,
                    "width": w,
                    "height": h,
                    "mips": mips,
                    "tier": tier,
                    "flags": flags,
                    "micro_var": micro_var,
                    "mip0": dat_f.read(mip0_bytes),
                }
            )
    return kind, gen_ver, entries


# ---------------------------------------------------------------------------
# Pure-Stdlib 2D Radix-2 FFT + MapSynth Micro-Statistics (`micro_stats.rs`, `ab.rs`, `calib.rs`)
# ---------------------------------------------------------------------------

def _fft1d(x: List[complex], invert: bool = False) -> List[complex]:
    n = len(x)
    a = list(x)
    j = 0
    for i in range(1, n):
        bit = n >> 1
        while j & bit:
            j ^= bit
            bit >>= 1
        j ^= bit
        if i < j:
            a[i], a[j] = a[j], a[i]
    length = 2
    sign = 2.0 * math.pi if invert else -2.0 * math.pi
    while length <= n:
        ang = sign / length
        wlen = complex(math.cos(ang), math.sin(ang))
        half = length >> 1
        for i in range(0, n, length):
            w = 1.0 + 0.0j
            for k in range(half):
                u = a[i + k]
                v = a[i + k + half] * w
                a[i + k] = u + v
                a[i + k + half] = u - v
                w *= wlen
        length <<= 1
    if invert:
        inv_n = 1.0 / n
        a = [v * inv_n for v in a]
    return a


def _downsample_to_pow2(field: List[float], w: int, h: int, max_dim: int = 128) -> Tuple[int, List[float]]:
    """Resample field onto a power-of-two square grid <= max_dim for fast FFT integration."""
    side = 1
    target = min(max(w, h), max_dim)
    while side * 2 <= target:
        side *= 2
    side = max(side, 8)
    out = [0.0] * (side * side)
    sx = w / float(side)
    sy = h / float(side)
    for y in range(side):
        iy = min(int((y + 0.5) * sy), h - 1)
        row_src = iy * w
        row_dst = y * side
        for x in range(side):
            ix = min(int((x + 0.5) * sx), w - 1)
            out[row_dst + x] = field[row_src + ix]
    return side, out


def _periodic_frankot_chellappa(dx: List[float], dy: List[float], w: int, h: int) -> Tuple[int, List[float]]:
    """Integrate periodic slope field (dx, dy) into normalized [0, 1] height via 2D radix-2 FFT."""
    n, dxs = _downsample_to_pow2(dx, w, h, max_dim=128)
    _, dys = _downsample_to_pow2(dy, w, h, max_dim=128)

    # Row FFTs then column FFTs.
    fx_rows = [_fft1d([complex(dxs[y * n + x], 0.0) for x in range(n)]) for y in range(n)]
    fy_rows = [_fft1d([complex(dys[y * n + x], 0.0) for x in range(n)]) for y in range(n)]
    fx_2d = [[0j] * n for _ in range(n)]
    fy_2d = [[0j] * n for _ in range(n)]
    for x in range(n):
        col_x = _fft1d([fx_rows[y][x] for y in range(n)])
        col_y = _fft1d([fy_rows[y][x] for y in range(n)])
        for y in range(n):
            fx_2d[y][x] = col_x[y]
            fy_2d[y][x] = col_y[y]

    freqs = [((k if k < n // 2 else k - n) / float(n)) * 2.0 * math.pi for k in range(n)]
    z_spec = [[0j] * n for _ in range(n)]
    for y in range(n):
        wy = freqs[y]
        wy2 = wy * wy
        for x in range(n):
            wx = freqs[x]
            denom = wx * wx + wy2
            if denom > 1e-12:
                z_spec[y][x] = (-1j * wx * fx_2d[y][x] - 1j * wy * fy_2d[y][x]) / denom

    # Inverse 2D FFT.
    z_cols = [[0j] * n for _ in range(n)]
    for x in range(n):
        col = _fft1d([z_spec[y][x] for y in range(n)], invert=True)
        for y in range(n):
            z_cols[y][x] = col[y]
    z_flat = [0.0] * (n * n)
    lo = float("inf")
    hi = float("-inf")
    for y in range(n):
        row = _fft1d(z_cols[y], invert=True)
        base = y * n
        for x in range(n):
            v = row[x].real
            z_flat[base + x] = v
            if v < lo:
                lo = v
            if v > hi:
                hi = v
    span = hi - lo
    if span > 1e-8:
        inv = 1.0 / span
        z_flat = [min(max((v - lo) * inv, 0.0), 1.0) for v in z_flat]
    else:
        z_flat = [0.0] * (n * n)
    return n, z_flat


def _minkowski_at(norm_h: List[float], n: int, threshold: float) -> Tuple[float, float, float, float]:
    """Exact MapSynth 8-connected bit-quad Minkowski functionals (V, S, chi) on periodic torus."""
    fg = [1 if v >= threshold else 0 for v in norm_h]
    fg_sum = 0
    edges = 0
    q1 = 0
    q3 = 0
    qd = 0
    for y in range(n):
        yn = (y + 1) % n
        r0 = y * n
        r1 = yn * n
        for x in range(n):
            xn = (x + 1) % n
            b00 = fg[r0 + x]
            b10 = fg[r0 + xn]
            b01 = fg[r1 + x]
            b11 = fg[r1 + xn]
            fg_sum += b00
            if b00 != b10:
                edges += 1
            if b00 != b01:
                edges += 1
            s = b00 + b10 + b01 + b11
            if s == 1:
                q1 += 1
            elif s == 3:
                q3 += 1
            elif s == 2 and b00 == b11:
                qd += 1
    area = fg_sum / float(n * n)
    perimeter = edges / float(n)
    euler = (q1 - q3 - 2 * qd) / 4.0
    return (threshold, area, perimeter, euler)


def _blur_121(f: List[float], w: int, h: int) -> List[float]:
    tmp = [0.0] * (w * h)
    for y in range(h):
        r = y * w
        for x in range(w):
            xm = w - 1 if x == 0 else x - 1
            xp = 0 if x + 1 == w else x + 1
            tmp[r + x] = 0.25 * (f[r + xm] + 2.0 * f[r + x] + f[r + xp])
    out = [0.0] * (w * h)
    for y in range(h):
        ym = (h - 1 if y == 0 else y - 1) * w
        y0 = y * w
        yp = (0 if y + 1 == h else y + 1) * w
        for x in range(w):
            out[y0 + x] = 0.25 * (tmp[ym + x] + 2.0 * tmp[y0 + x] + tmp[yp + x])
    return out


def _band_energy_db(field: List[float], w: int, h: int, bands: int = 8) -> List[float]:
    """MapSynth ab.rs octave band-pass energy spectrum in dB (finest -> coarsest)."""
    # Cap base resolution at 128 for fast pure-Python octave pyramid.
    if max(w, h) > 128:
        n, cur = _downsample_to_pow2(field, w, h, max_dim=128)
        cw, ch = n, n
    else:
        cur = list(field)
        cw, ch = w, h
    out: List[float] = []
    for _ in range(bands):
        if min(cw, ch) <= 8:
            break
        b = _blur_121(_blur_121(cur, cw, ch), cw, ch)
        cnt = cw * ch
        mean_d = sum(cur[i] - b[i] for i in range(cnt)) / float(cnt)
        var = sum((cur[i] - b[i] - mean_d) ** 2 for i in range(cnt)) / float(cnt)
        out.append(10.0 * math.log10(max(var, 1e-12)))
        nw, nh = cw // 2, ch // 2
        nxt = [0.0] * (nw * nh)
        for y in range(nh):
            r0 = (y * 2) * cw
            r1 = (y * 2 + 1) * cw
            rd = y * nw
            for x in range(nw):
                x2 = x * 2
                nxt[rd + x] = 0.25 * (b[r0 + x2] + b[r0 + x2 + 1] + b[r1 + x2] + b[r1 + x2 + 1])
        cur, cw, ch = nxt, nw, nh
    return out


@dataclass
class NormalMicroStats:
    name: str
    width: int
    height: int
    mean_nx: float
    mean_ny: float
    srgb_warning: bool
    slope_mean: float
    slope_std: float
    slope_skew: float
    slope_kurtosis: float
    mean_tilt_deg: float
    octave_slope_db: List[float]
    azimuth_hist: List[float]
    tilt_hist: List[float]
    minkowski: List[Tuple[float, float, float, float]]


def analyze_normal_map(nx: List[float], ny: List[float], w: int, h: int, name: str = "normal") -> NormalMicroStats:
    total = w * h
    sum_nx = 0.0
    sum_ny = 0.0
    slope_mag_sum = 0.0
    slope_sum = 0.0
    tilt_deg_sum = 0.0
    dx_list = [0.0] * total
    dy_list = [0.0] * total
    horiz_list = [0.0] * total
    az_hist = [0.0] * 16
    az_w_sum = 0.0
    tilt_hist = [0.0] * 8

    inv_tau_16 = 16.0 / (2.0 * math.pi)
    inv_halfpi_8 = 8.0 / (0.5 * math.pi)
    rad2deg = 180.0 / math.pi

    for i in range(total):
        x = nx[i]
        y = ny[i]
        if not (math.isfinite(x) and math.isfinite(y)):
            x, y = 0.0, 0.0
        sum_nx += x
        sum_ny += y
        xy2 = x * x + y * y
        nz = math.sqrt(max(0.0, 1.0 - xy2))
        nz_c = nz if nz >= MIN_NZ else MIN_NZ
        dx = -x / nz_c
        dy = -y / nz_c
        dx_list[i] = dx
        dy_list[i] = dy
        slope_mag_sum += math.hypot(dx, dy)
        slope_sum += dx + dy

        horiz = math.sqrt(min(max(xy2, 0.0), 1.0))
        horiz_list[i] = horiz
        if horiz > 1e-8:
            az = math.atan2(y, x) % (2.0 * math.pi)
            abin = min(int(az * inv_tau_16), 15)
            az_hist[abin] += horiz
            az_w_sum += horiz

        tilt = math.acos(min(max(nz, 0.0), 1.0))
        tilt_deg_sum += tilt * rad2deg
        tbin = min(int(tilt * inv_halfpi_8), 7)
        tilt_hist[tbin] += 1.0

    mean_nx = sum_nx / float(total)
    mean_ny = sum_ny / float(total)
    srgb_warn = abs(mean_nx) > 0.18 or abs(mean_ny) > 0.18
    slope_mean = slope_mag_sum / float(total)
    mean_tilt_deg = tilt_deg_sum / float(total)

    sc = float(total * 2)
    smean = slope_sum / sc
    m2 = 0.0
    m3 = 0.0
    m4 = 0.0
    for i in range(total):
        d1 = dx_list[i] - smean
        d1_2 = d1 * d1
        m2 += d1_2
        m3 += d1_2 * d1
        m4 += d1_2 * d1_2
        d2 = dy_list[i] - smean
        d2_2 = d2 * d2
        m2 += d2_2
        m3 += d2_2 * d2
        m4 += d2_2 * d2_2
    m2 /= sc
    m3 /= sc
    m4 /= sc
    if m2 <= 1e-18:
        slope_std, slope_skew, slope_kurtosis = 0.0, 0.0, 0.0
    else:
        slope_std = math.sqrt(m2)
        slope_skew = m3 / (slope_std * m2)
        slope_kurtosis = m4 / (m2 * m2)

    azimuth_out = [1.0 / 16.0] * 16 if az_w_sum <= 1e-12 else [v / az_w_sum for v in az_hist]
    tilt_out = [v / float(total) for v in tilt_hist]

    octave_db = _band_energy_db(horiz_list, w, h, bands=8)
    fn, norm_h = _periodic_frankot_chellappa(dx_list, dy_list, w, h)
    mink = [_minkowski_at(norm_h, fn, t) for t in MINKOWSKI_THRESHOLDS]

    return NormalMicroStats(
        name=name,
        width=w,
        height=h,
        mean_nx=mean_nx,
        mean_ny=mean_ny,
        srgb_warning=srgb_warn,
        slope_mean=slope_mean,
        slope_std=slope_std,
        slope_skew=slope_skew,
        slope_kurtosis=slope_kurtosis,
        mean_tilt_deg=mean_tilt_deg,
        octave_slope_db=octave_db,
        azimuth_hist=azimuth_out,
        tilt_hist=tilt_out,
        minkowski=mink,
    )


def format_mstat(st: NormalMicroStats, size_m: float = 1.0) -> str:
    safe_name = "_".join(st.name.split()) or "-"
    lines = [
        "mstat 1",
        f"name {safe_name}",
        f"size_m {size_m:.6f}",
        f"slope {st.slope_mean:.6f} {st.slope_std:.6f} {st.slope_skew:.6f} {st.slope_kurtosis:.6f}",
        "azimuth " + " ".join(f"{v:.6f}" for v in st.azimuth_hist),
        "tilt " + " ".join(f"{v:.6f}" for v in st.tilt_hist),
        "octaves_db " + " ".join(f"{v:.3f}" for v in st.octave_slope_db),
    ]
    for t, area, perim, euler in st.minkowski:
        lines.append(f"mink {t:.2f} {area:.6f} {perim:.6f} {euler:.3f}")
    if st.srgb_warning:
        lines.append(
            f"# warning: possible sRGB-encoded normal map (mean_nx={st.mean_nx:+.3f}, mean_ny={st.mean_ny:+.3f})"
        )
    return "\n".join(lines) + "\n"


def _quantiles17(vals: List[float], lo: float, hi: float) -> List[float]:
    s = sorted(min(max(v, lo), hi) for v in vals)
    n = len(s)
    q = [s[int((k / 16.0) * (n - 1))] for k in range(17)]
    for k in range(1, 17):
        if q[k] <= q[k - 1]:
            q[k] = q[k - 1] + 1e-6
    return q


def fit_quantile_curve_17(src: List[float], dst: List[float]) -> Tuple[List[float], List[float]]:
    q_from = _quantiles17(src, 0.0, 1.0)
    q_to = _quantiles17(dst, 0.06, 0.98)
    for k in range(1, 17):
        if q_to[k] < q_to[k - 1]:
            q_to[k] = q_to[k - 1]
    return q_from, q_to


def map_curve_17(v: float, q_from: List[float], q_to: List[float]) -> float:
    if v <= q_from[0]:
        return q_to[0]
    for k in range(1, 17):
        if v <= q_from[k]:
            t = (v - q_from[k - 1]) / max(q_from[k] - q_from[k - 1], 1e-6)
            return q_to[k - 1] + t * (q_to[k] - q_to[k - 1])
    return q_to[16]


def write_calib_curve(path: Path, q_from: List[float], q_to: List[float], note: str = "") -> None:
    vals = q_from + q_to
    header = "# AC:FA 17-quantile roughness calibration curve (MapSynth calib.rs format)\n"
    if note:
        header += f"# {note}\n"
    line = " ".join(f"{v:.6f}" for v in vals) + "\n"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(header + line, encoding="utf-8")


# ---------------------------------------------------------------------------
# CLI Commands & Self-Test
# ---------------------------------------------------------------------------

def run_self_test() -> int:
    n = 64
    # 1. Smooth sine vs sharp faceted panel groove: Pearson kurtosis separation.
    sine_h = [0.0] * (n * n)
    groove_h = [0.0] * (n * n)
    for y in range(n):
        v = (y / float(n)) * 2.0 * math.pi
        for x in range(n):
            u = (x / float(n)) * 2.0 * math.pi
            sine_h[y * n + x] = 0.05 * math.sin(u * 2.0) * math.cos(v * 2.0)
            if 14 <= x < 17 or 30 <= y < 33:
                groove_h[y * n + x] = -0.18

    def height_to_normals(hf: List[float]) -> Tuple[List[float], List[float]]:
        nx = [0.0] * (n * n)
        ny = [0.0] * (n * n)
        for y in range(n):
            ym = (y - 1) % n
            yp = (y + 1) % n
            for x in range(n):
                xm = (x - 1) % n
                xp = (x + 1) % n
                dx = (hf[y * n + xp] - hf[y * n + xm]) * 0.5 * n
                dy = (hf[yp * n + x] - hf[ym * n + x]) * 0.5 * n
                inv_l = 1.0 / math.sqrt(dx * dx + dy * dy + 1.0)
                nx[y * n + x] = -dx * inv_l
                ny[y * n + x] = -dy * inv_l
        return nx, ny

    snx, sny = height_to_normals(sine_h)
    gnx, gny = height_to_normals(groove_h)
    st_sine = analyze_normal_map(snx, sny, n, n, "smooth_sine")
    st_panel = analyze_normal_map(gnx, gny, n, n, "panel_groove")
    assert st_panel.slope_kurtosis > st_sine.slope_kurtosis * 3.0, (
        f"Expected panel kurtosis >> smooth sine ({st_panel.slope_kurtosis:.2f} vs {st_sine.slope_kurtosis:.2f})"
    )

    # 2. Minkowski Euler chi: single island -> +1.0, single hole -> -1.0.
    m = 32
    island = [1.0 if (10 <= x < 20 and 10 <= y < 20) else 0.0 for y in range(m) for x in range(m)]
    hole = [1.0 - v for v in island]
    _, _, _, chi_island = _minkowski_at(island, m, 0.5)
    _, _, _, chi_hole = _minkowski_at(hole, m, 0.5)
    assert abs(chi_island - 1.0) < 1e-5, f"Expected chi=+1, got {chi_island}"
    assert abs(chi_hole - (-1.0)) < 1e-5, f"Expected chi=-1, got {chi_hole}"

    # 3. sRGB-encoded normal QA detector.
    srgb_bias = (0.5 ** (1.0 / 2.2)) * 2.0 - 1.0
    st_srgb = analyze_normal_map([srgb_bias] * (m * m), [srgb_bias] * (m * m), m, m, "srgb_bad")
    assert st_srgb.srgb_warning, "Expected sRGB normal bias warning"

    # 4. 17-quantile calibration curve round-trip.
    rng = random.Random(42)
    src = [min(max(rng.gauss(0.55, 0.12), 0.15), 0.85) for _ in range(4096)]
    dst = [min(max(rng.gauss(0.65, 0.22), 0.08), 0.97) for _ in range(4096)]
    qf, qt = fit_quantile_curve_17(src, dst)
    mapped = [map_curve_17(v, qf, qt) for v in src]
    mean_m = sum(mapped) / len(mapped)
    mean_d = sum(dst) / len(dst)
    assert abs(mean_m - mean_d) < 0.02, f"Curve mean mismatch: {mean_m:.3f} vs {mean_d:.3f}"

    print(
        f"[PASS] self-test: sine_kurt={st_sine.slope_kurtosis:.2f}, "
        f"panel_kurt={st_panel.slope_kurtosis:.2f}, "
        f"chi_island={chi_island:+.1f}, chi_hole={chi_hole:+.1f}, "
        f"srgb_qa=OK, curve17_mean={mean_m:.3f} vs {mean_d:.3f}"
    )
    return 0


def cmd_audit(args: argparse.Namespace) -> int:
    target = Path(args.target)
    stats_list: List[NormalMicroStats] = []

    if target.is_file() and target.suffix.lower() == ".idx":
        kind, gen_ver, entries = read_acfa_cache(target, limit=args.limit)
        print(f"# AC:FA Cache Audit: {target.name} (kind={kind}, gen_ver={gen_ver}, entries={len(entries)})")
        if kind == "normal":
            for e in entries:
                nx, ny = decode_bc5_mip0(e["mip0"], e["width"], e["height"])
                stats_list.append(analyze_normal_map(nx, ny, e["width"], e["height"], f"{e['hash']:016X}_t{e['tier']}"))
        else:
            print("| Hash | Size | Tier | Rough Mean | Rough Std | p05..p95 | F0 Luma Mean |")
            print("|---|---:|---:|---:|---:|---|---:|")
            for e in entries:
                f0_lum, alpha = decode_bc3_mip0(e["mip0"], e["width"], e["height"])
                n_px = len(alpha)
                r_mean = sum(alpha) / n_px
                r_std = math.sqrt(sum((v - r_mean) ** 2 for v in alpha) / n_px)
                sa = sorted(alpha)
                p05, p95 = sa[int(0.05 * (n_px - 1))], sa[int(0.95 * (n_px - 1))]
                f_mean = sum(f0_lum) / n_px
                print(
                    f"| `{e['hash']:016X}` | {e['width']}x{e['height']} | T{e['tier']} | "
                    f"{r_mean:.3f} | {r_std:.3f} | {p05:.2f}..{p95:.2f} | {f_mean:.3f} |"
                )
            return 0
    else:
        exts = (".dds", ".ppm", ".png", ".jpg", ".jpeg")
        paths = [target] if target.is_file() else sorted(
            p for p in target.rglob("*") if p.suffix.lower() in exts
        )
        if args.limit > 0:
            paths = paths[: args.limit]
        for p in paths:
            w, h, nx, ny = load_normal_file(p)
            stats_list.append(analyze_normal_map(nx, ny, w, h, p.stem))

    if not stats_list:
        print("No normal maps found to audit.")
        return 1

    print("| Surface | Size | Tilt(deg) | SlopeMean | Kurtosis | Chi@0.50 | sRGB QA | Octave dB (fine->coarse) |")
    print("|---|---:|---:|---:|---:|---:|---|---|")
    for st in stats_list:
        chi50 = st.minkowski[2][3]
        qa = "WARN(sRGB?)" if st.srgb_warning else "OK"
        octs = " ".join(f"{v:.1f}" for v in st.octave_slope_db[:5])
        print(
            f"| `{st.name}` | {st.width}x{st.height} | {st.mean_tilt_deg:.1f} | "
            f"{st.slope_mean:.3f} | {st.slope_kurtosis:.2f} | {chi50:+.1f} | {qa} | `{octs}` |"
        )
        if args.mstat_dir:
            out_p = Path(args.mstat_dir) / f"{st.name}.mstat"
            out_p.parent.mkdir(parents=True, exist_ok=True)
            out_p.write_text(format_mstat(st), encoding="utf-8")

    kurts = sorted(s.slope_kurtosis for s in stats_list)
    tilts = sorted(s.mean_tilt_deg for s in stats_list)
    mid = len(stats_list) // 2
    warns = sum(1 for s in stats_list if s.srgb_warning)
    print(
        f"\nSummary ({len(stats_list)} normals): median_tilt={tilts[mid]:.1f} deg, "
        f"median_kurtosis={kurts[mid]:.2f} (Gaussian=3.0, crisp facets>5.0), "
        f"sRGB_QA_warnings={warns}"
    )
    return 0


def cmd_fit_rough(args: argparse.Namespace) -> int:
    def gather_roughness(spec: str, limit: int) -> List[float]:
        p = Path(spec)
        samples: List[float] = []
        if p.is_file() and p.suffix.lower() == ".idx":
            kind, _, entries = read_acfa_cache(p, limit=limit)
            if kind != "spec":
                raise ValueError(f"Expected specular .idx ('ASPI'), got {kind}")
            for e in entries:
                _, alpha = decode_bc3_mip0(e["mip0"], e["width"], e["height"])
                samples.extend(alpha[::8])
        else:
            exts = (".dds", ".pgm", ".ppm", ".png", ".jpg", ".jpeg")
            files = [p] if p.is_file() else sorted(f for f in p.rglob("*") if f.suffix.lower() in exts)
            if limit > 0:
                files = files[:limit]
            for f in files:
                samples.extend(load_roughness_file(f)[::8])
        if not samples:
            raise ValueError(f"No roughness samples found in {spec}")
        return samples

    src = gather_roughness(args.synth, args.limit)
    ref = gather_roughness(args.ref, args.limit)
    qf, qt = fit_quantile_curve_17(src, ref)
    out_path = Path(args.out)
    write_calib_curve(
        out_path,
        qf,
        qt,
        note=f"Fitted synth={args.synth} ({len(src)} px) -> ref={args.ref} ({len(ref)} px)",
    )
    s_mean = sum(src) / len(src)
    r_mean = sum(ref) / len(ref)
    print(f"Wrote 17-quantile roughness curve to {out_path}")
    print(f"  synth mean={s_mean:.3f} ({len(src)} samples)")
    print(f"  ref   mean={r_mean:.3f} ({len(ref)} samples)")
    return 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="AC:FA PBR Micro-Stats & 17-Quantile Calibration Tool")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_audit = sub.add_parser("audit", help="Audit BC5/BC3 cache .idx or DDS/PPM/PNG directory")
    p_audit.add_argument("target", help="Path to acfa_normals.idx, acfa_speculars.idx, DDS, or folder")
    p_audit.add_argument("--limit", type=int, default=64, help="Max entries to inspect (0=all)")
    p_audit.add_argument("--mstat-dir", default="", help="Optional output folder for .mstat 1 files")
    p_audit.set_defaults(func=cmd_audit)

    p_fit = sub.add_parser("fit-rough-curve", help="Fit 17-quantile roughness_curve.calib")
    p_fit.add_argument("--synth", required=True, help="AC:FA acfa_speculars.idx or DDS/PGM/PNG folder")
    p_fit.add_argument("--ref", required=True, help="Reference roughness PGM/PNG/JPG/DDS folder")
    p_fit.add_argument("--out", required=True, help="Output path (e.g. roughness_curve.calib)")
    p_fit.add_argument("--limit", type=int, default=64, help="Max files/entries per side")
    p_fit.set_defaults(func=cmd_fit_rough)

    p_test = sub.add_parser("self-test", help="Run math & QA self-tests")
    p_test.set_defaults(func=lambda _: run_self_test())

    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    raise SystemExit(main())
