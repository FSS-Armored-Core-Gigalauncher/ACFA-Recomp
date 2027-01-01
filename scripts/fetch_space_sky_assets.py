#!/usr/bin/env python3
"""
Armored Core: For Answer (AC:FA) — Real-Space Observatory Asset Builder
Downloads and validates 100% BSD-compatible (Public Domain / CC BY 4.0) official
astronomical catalogs and photography into config/space_sky/:

  1. Yale Bright Star Catalog 5th Edition (CDS V/50, Public Domain)
     -> config/space_sky/bsc5.acfastar (32 B/star binary: ICRS 3D pc + Vmag + Planckian RGB + M_V)
  2. ESO GigaGalaxy Zoom 360 deg Optical Milky Way Panorama (eso0932a, CC BY 4.0)
     -> config/space_sky/milkyway_eso0932a.jpg
  3. 8 WCS-Registered Official NASA/STScI Hubble, JWST & ESO Deep-Sky Photographs
     (Public Domain / CC BY 4.0) -> config/space_sky/dso/*.jpg + deepsky_catalog.ini
  4. config/space_sky/ATTRIBUTIONS.txt (complete license & credit ledger)

Pure Python 3 stdlib (no pip dependencies).
"""

from __future__ import annotations

import gzip
import math
import os
import pathlib
import struct
import subprocess
import sys
import urllib.request
from typing import Optional

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
OUT_DIR = REPO_ROOT / "config" / "space_sky"
DSO_DIR = OUT_DIR / "dso"
USER_AGENT = "ACFA-SpaceSky-AssetBuilder/1.0 (BSD-3-Clause)"

# Official Yale Bright Star Catalog 5th Ed. (Public Domain, NASA ADC / Harvard TDC / CDS V/50)
BSC5_URLS = [
    "http://tdc-www.harvard.edu/catalogs/bsc5.dat.gz",
    "https://cdsarc.cds.unistra.fr/ftp/cats/V/50/catalog.gz",
    "http://cdsarc.u-strasbg.fr/ftp/cats/V/50/catalog.gz",
]

# Official ESO 360-degree Optical Milky Way Panorama (CC BY 4.0, ESO/S. Brunier)
MILKYWAY_SOURCES = [
    ("milkyway_eso0932a.jpg", "https://cdn.eso.org/images/large/eso0932a.jpg"),
    ("milkyway_eso0932a.jpg", "https://cdn.eso.org/images/screen/eso0932a.jpg"),
]

# 8 Iconic Official Deep-Sky Objects with exact J2000 ICRS coordinates, angular diameters,
# position angles (East of North), distances (parsecs), and verified PD / CC BY 4.0 URLs.
# Note: angular_deg is the true physical visual diameter (major axis) on the celestial sphere.
DEEPSKY_OBJECTS = [
    {
        "id": "m31_andromeda",
        "name": "M31 Andromeda Galaxy",
        "filename": "m31_andromeda.jpg",
        "urls": [
            "https://cdn.esahubble.org/archives/images/screen/heic1112f.jpg",
            "https://noirlab.edu/public/media/archives/images/screen/noao-m31.jpg",
        ],
        "ra_deg": 10.684708,
        "dec_deg": 41.268750,
        "ang_deg": 3.167,      # ~190 arcmin (~6 full Moons!)
        "pa_deg": 35.0,
        "dist_pc": 778000.0,
        "hdr_gain": 1.35,
        "vignette_inner": 0.42,
        "vignette_outer": 0.92,
        "black_floor": 0.015,
        "license": "CC BY 4.0",
        "credit": "NASA, ESA, and R. Gendler / NOIRLab (heic1112f / noao-m31)",
    },
    {
        "id": "m42_orion",
        "name": "M42 Great Orion Nebula",
        "filename": "m42_orion.jpg",
        "urls": [
            "https://cdn.esahubble.org/archives/images/screen/heic0601a.jpg",
            "https://cdn.eso.org/images/screen/eso1625a.jpg",
        ],
        "ra_deg": 83.822083,
        "dec_deg": -5.391111,
        "ang_deg": 1.42,       # ~85 arcmin
        "pa_deg": 0.0,
        "dist_pc": 412.0,
        "hdr_gain": 1.45,
        "vignette_inner": 0.45,
        "vignette_outer": 0.94,
        "black_floor": 0.018,
        "license": "CC BY 4.0 / Public Domain",
        "credit": "NASA, ESA, M. Robberto (STScI/ESA) and the Hubble Space Telescope Orion Treasury Project Team (heic0601a)",
    },
    {
        "id": "ngc3372_carina",
        "name": "NGC 3372 Carina Nebula",
        "filename": "ngc3372_carina.jpg",
        "urls": [
            "https://cdn.esahubble.org/archives/images/screen/heic0707a.jpg",
            "https://cdn.eso.org/images/screen/eso1208a.jpg",
        ],
        "ra_deg": 161.265000,
        "dec_deg": -59.867778,
        "ang_deg": 2.00,       # ~120 arcmin
        "pa_deg": 0.0,
        "dist_pc": 2600.0,
        "hdr_gain": 1.40,
        "vignette_inner": 0.45,
        "vignette_outer": 0.94,
        "black_floor": 0.018,
        "license": "CC BY 4.0 / Public Domain",
        "credit": "NASA, ESA, N. Smith (University of California, Berkeley), and The Hubble Heritage Team (STScI/AURA) (heic0707a)",
    },
    {
        "id": "lmc_magellanic",
        "name": "Large Magellanic Cloud",
        "filename": "lmc_magellanic.jpg",
        "urls": [
            "https://cdn.eso.org/images/screen/magellan-ch17-bardon-cc.jpg",
        ],
        "ra_deg": 80.894167,
        "dec_deg": -69.756111,
        "ang_deg": 10.75,      # ~645 arcmin
        "pa_deg": 170.0,
        "dist_pc": 49970.0,
        "hdr_gain": 0.95,
        "vignette_inner": 0.40,
        "vignette_outer": 0.92,
        "black_floor": 0.020,
        "license": "CC BY 4.0",
        "credit": "ESO / B. Bardon (magellan-ch17-bardon-cc)",
    },
    {
        "id": "m16_pillars",
        "name": "M16 Eagle Nebula (Pillars of Creation)",
        "filename": "m16_pillars.jpg",
        "urls": [
            "https://cdn.esawebb.org/archives/images/screen/weic2216a.jpg",
        ],
        "ra_deg": 274.700000,
        "dec_deg": -13.806667,
        "ang_deg": 0.65,       # ~39 arcmin (entire M16 nebula region)
        "pa_deg": 0.0,
        "dist_pc": 1740.0,
        "hdr_gain": 1.45,
        "vignette_inner": 0.42,
        "vignette_outer": 0.92,
        "black_floor": 0.018,
        "license": "CC BY 4.0 / Public Domain",
        "credit": "NASA, ESA, CSA, STScI (JWST NIRCam, weic2216a)",
    },
    {
        "id": "m51_whirlpool",
        "name": "M51 Whirlpool Galaxy",
        "filename": "m51_whirlpool.jpg",
        "urls": [
            "https://cdn.esahubble.org/archives/images/screen/heic0506a.jpg",
            "https://stsci-opo.org/STScI-01EVSZFETKMVAB5X71R31974XD.png",
        ],
        "ra_deg": 202.469583,
        "dec_deg": 47.195250,
        "ang_deg": 0.38,       # ~23 arcmin visual frame (true core ~11 arcmin)
        "pa_deg": 172.0,
        "dist_pc": 8580000.0,
        "hdr_gain": 1.45,
        "vignette_inner": 0.42,
        "vignette_outer": 0.92,
        "black_floor": 0.015,
        "license": "CC BY 4.0 / Public Domain",
        "credit": "NASA, ESA, S. Beckwith (STScI), and The Hubble Heritage Team (STScI/AURA) (heic0506a)",
    },
    {
        "id": "m104_sombrero",
        "name": "M104 Sombrero Galaxy",
        "filename": "m104_sombrero.jpg",
        "urls": [
            "https://cdn.esahubble.org/archives/images/screen/opo0328a.jpg",
        ],
        "ra_deg": 189.997625,
        "dec_deg": -11.623056,
        "ang_deg": 0.30,       # ~18 arcmin frame
        "pa_deg": 90.0,
        "dist_pc": 9550000.0,
        "hdr_gain": 1.50,
        "vignette_inner": 0.40,
        "vignette_outer": 0.90,
        "black_floor": 0.015,
        "license": "Public Domain / CC BY 4.0",
        "credit": "NASA and The Hubble Heritage Team (STScI/AURA) (opo0328a)",
    },
    {
        "id": "m8_lagoon",
        "name": "M8 Lagoon Nebula",
        "filename": "m8_lagoon.jpg",
        "urls": [
            "https://cdn.esahubble.org/archives/images/screen/heic1808a.jpg",
            "https://cdn.eso.org/images/screen/eso1403a.jpg",
        ],
        "ra_deg": 270.904167,
        "dec_deg": -24.386667,
        "ang_deg": 1.50,       # ~90 arcmin
        "pa_deg": 0.0,
        "dist_pc": 1250.0,
        "hdr_gain": 1.40,
        "vignette_inner": 0.44,
        "vignette_outer": 0.93,
        "black_floor": 0.018,
        "license": "CC BY 4.0 / Public Domain",
        "credit": "NASA, ESA, STScI (Hubble 28th Anniversary, heic1808a)",
    },
]


def download_first(urls: list[str], dst: pathlib.Path, force: bool = False) -> Optional[str]:
    if dst.exists() and dst.stat().st_size > 4096 and not force:
        return f"cached ({dst.stat().st_size:,} B)"
    dst.parent.mkdir(parents=True, exist_ok=True)
    last_err = None
    for url in urls:
        tmp = dst.with_suffix(dst.suffix + ".tmp")
        try:
            req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
            with urllib.request.urlopen(req, timeout=30) as resp:
                data = resp.read()
            if len(data) < 2048:
                raise RuntimeError(f"response too small ({len(data)} B)")
            tmp.write_bytes(data)
            tmp.replace(dst)
            return f"downloaded {len(data):,} B from {url}"
        except Exception as exc:
            # On Windows, Python's OpenSSL bundle can miss intermediate CAs (e.g. cdn.eso.org)
            # that Windows Schannel validates cleanly via built-in curl.exe.
            if os.name == "nt":
                try:
                    cp = subprocess.run(
                        [
                            "curl.exe",
                            "-fsSL",
                            "--max-time",
                            "45",
                            "-A",
                            USER_AGENT,
                            "-o",
                            str(tmp),
                            url,
                        ],
                        capture_output=True,
                        text=True,
                        check=False,
                    )
                    if cp.returncode == 0 and tmp.exists() and tmp.stat().st_size >= 2048:
                        sz = tmp.stat().st_size
                        tmp.replace(dst)
                        return f"downloaded {sz:,} B via curl(Schannel) from {url}"
                    if tmp.exists():
                        tmp.unlink(missing_ok=True)
                    last_err = f"{url}: {exc} | curl rc={cp.returncode} {cp.stderr.strip()}"
                except Exception as cexc:
                    last_err = f"{url}: {exc} | curl: {cexc}"
            else:
                last_err = f"{url}: {exc}"
    print(f"  [WARN] Failed to fetch {dst.name}: {last_err}", file=sys.stderr)
    return None


def bv_to_teff_kelvin(bv: float) -> float:
    """Ballesteros (2012) formula mapping Johnson B-V color index to effective temperature (K)."""
    bv_c = max(-0.40, min(2.00, bv))
    return 4600.0 * (1.0 / (0.92 * bv_c + 1.7) + 1.0 / (0.92 * bv_c + 0.62))


def planck_kelvin_to_linear_rgb(temp_k: float) -> tuple[float, float, float]:
    """
    Physically integrates Planck's blackbody law against CIE 1931 2-deg color matching
    Gaussian fits (Wyman et al. 2013) from 380..780 nm, converts XYZ -> Linear Rec.709 RGB,
    clamps gamut cleanly, and normalizes to unit Rec.709 luminance so Pogson magnitude controls
    brightness independently of chromaticity.
    """
    t = max(1800.0, min(40000.0, temp_k))

    def x_bar(w: float) -> float:
        t1 = (w - 442.0) * (0.0624 if w < 442.0 else 0.0374)
        t2 = (w - 599.8) * (0.0264 if w < 599.8 else 0.0323)
        t3 = (w - 501.1) * (0.0490 if w < 501.1 else 0.0382)
        return 0.362 * math.exp(-0.5 * t1 * t1) + 1.056 * math.exp(-0.5 * t2 * t2) - 0.065 * math.exp(-0.5 * t3 * t3)

    def y_bar(w: float) -> float:
        t1 = (w - 568.8) * (0.0213 if w < 568.8 else 0.0247)
        t2 = (w - 530.9) * (0.0613 if w < 530.9 else 0.0322)
        return 0.821 * math.exp(-0.5 * t1 * t1) + 0.286 * math.exp(-0.5 * t2 * t2)

    def z_bar(w: float) -> float:
        t1 = (w - 437.0) * (0.0845 if w < 437.0 else 0.0278)
        t2 = (w - 459.0) * (0.0385 if w < 459.0 else 0.0725)
        return 1.217 * math.exp(-0.5 * t1 * t1) + 0.681 * math.exp(-0.5 * t2 * t2)

    # h*c / k_B = 1.438776877e4 um*K (work in micrometers so values stay O(1) without underflow)
    c2_um = 14387.76877
    X = Y = Z = 0.0
    for nm in range(380, 785, 5):
        w = float(nm)
        w_um = w * 1e-3
        expo = min(700.0, c2_um / (w_um * t))
        rad = (1.0 / (w_um ** 5)) / math.expm1(expo)
        X += rad * x_bar(w)
        Y += rad * y_bar(w)
        Z += rad * z_bar(w)

    # CIE XYZ (D65) -> Linear Rec.709 / sRGB
    r = 3.2404542 * X - 1.5371385 * Y - 0.4985314 * Z
    g = -0.9692660 * X + 1.8760108 * Y + 0.0415560 * Z
    b = 0.0556434 * X - 0.2040259 * Y + 1.0572252 * Z

    # Desaturate gently toward white only if out-of-gamut (<0)
    min_c = min(r, g, b)
    if min_c < 0.0:
        luma_raw = max(0.2126 * r + 0.7152 * g + 0.0722 * b, 1e-30)
        s = luma_raw / (luma_raw - min_c)
        r = luma_raw + (r - luma_raw) * s
        g = luma_raw + (g - luma_raw) * s
        b = luma_raw + (b - luma_raw) * s

    r = max(0.0, r)
    g = max(0.0, g)
    b = max(0.0, b)
    luma = max(0.2126 * r + 0.7152 * g + 0.0722 * b, 1e-30)
    return (r / luma, g / luma, b / luma)


def estimate_mv_from_spectral(sp: str, bv: float) -> float:
    """Photometric absolute magnitude M_V fallback when trigonometric parallax is missing/noisy."""
    s = sp.strip()
    # Luminosity class override
    if "Ia" in s:
        return -6.5
    if "Ib" in s or "Iab" in s:
        return -4.5
    if "II" in s and "III" not in s:
        return -2.2
    if "III" in s:
        return 0.4
    if "IV" in s:
        return 2.4
    # Main sequence M_V approximate polynomial vs B-V
    bv_c = max(-0.35, min(1.80, bv))
    return 1.2 + 5.6 * bv_c


def parse_and_bake_bsc5(gz_path: pathlib.Path, out_bin: pathlib.Path) -> int:
    raw_lines = gzip.decompress(gz_path.read_bytes()).decode("ascii", errors="replace").splitlines()
    stars: list[tuple[int, str, float, float, float, float, float, float, float, float, float]] = []

    for line in raw_lines:
        if len(line) < 107:
            continue
        hr_str = line[0:4].strip()
        rah_s = line[75:77].strip()
        ram_s = line[77:79].strip()
        ras_s = line[79:83].strip()
        de_sign_s = line[83:84].strip()
        ded_s = line[84:86].strip()
        dem_s = line[86:88].strip()
        des_s = line[88:90].strip()
        vmag_s = line[102:107].strip()
        if not (hr_str and rah_s and ded_s and vmag_s):
            continue
        try:
            hr = int(hr_str)
            ra_deg = (float(rah_s) + float(ram_s) / 60.0 + float(ras_s) / 3600.0) * 15.0
            dec_abs = float(ded_s) + float(dem_s) / 60.0 + float(des_s) / 3600.0
            dec_deg = -dec_abs if de_sign_s == "-" else dec_abs
            vmag = float(vmag_s)
        except ValueError:
            continue

        bv = 0.55  # Neutral G-type fallback if B-V omitted
        if len(line) >= 114:
            bv_s = line[109:114].strip()
            if bv_s:
                try:
                    bv = float(bv_s)
                except ValueError:
                    pass

        sp = line[127:147].strip() if len(line) >= 147 else ""
        plx_arcsec = 0.0
        if len(line) >= 166:
            plx_s = line[161:166].strip()
            if plx_s:
                try:
                    plx_arcsec = float(plx_s)
                except ValueError:
                    pass

        # Heliocentric distance in parsecs
        if plx_arcsec >= 0.004:
            dist_pc = 1.0 / plx_arcsec
        else:
            mv_est = estimate_mv_from_spectral(sp, bv)
            dist_pc = 10.0 * (10.0 ** (0.2 * (vmag - mv_est)))
            dist_pc = max(15.0, min(2500.0, dist_pc))

        # Keep exact catalog Vmag at Sol (0,0,0): M_V = Vmag - 5*log10(d / 10)
        abs_mv = vmag - 5.0 * math.log10(max(dist_pc, 0.1) / 10.0)

        # Standard right-handed ICRS J2000 Cartesian unit vector
        ra_rad = math.radians(ra_deg)
        dec_rad = math.radians(dec_deg)
        cos_d = math.cos(dec_rad)
        dx = cos_d * math.cos(ra_rad)
        dy = cos_d * math.sin(ra_rad)
        dz = math.sin(dec_rad)

        px = dx * dist_pc
        py = dy * dist_pc
        pz = dz * dist_pc

        teff = bv_to_teff_kelvin(bv)
        cr, cg, cb = planck_kelvin_to_linear_rgb(teff)
        name = line[4:14].strip()
        stars.append((hr, name, px, py, pz, vmag, cr, cg, cb, abs_mv, dist_pc))

    # Sort brightest first so GPU tile overflow (if any ever occurs) always preserves bright stars
    stars.sort(key=lambda s: s[5])

    out_bin.parent.mkdir(parents=True, exist_ok=True)
    tmp = out_bin.with_suffix(".acfastar.tmp")
    with tmp.open("wb") as f:
        # 32-byte header: magic="ACST", version=1, count, stride=32, reserved[4]
        f.write(struct.pack("<4s7I", b"ACST", 1, len(stars), 32, 0, 0, 0, 0))
        for s in stars:
            f.write(struct.pack("<8f", s[2], s[3], s[4], s[5], s[6], s[7], s[8], s[9]))
    tmp.replace(out_bin)

    print(f"  Baked {len(stars)} real BSC5 stars -> {out_bin} ({out_bin.stat().st_size:,} B)")
    # Verification printout of well-known benchmark stars
    by_hr = {s[0]: s for s in stars}
    for hr_id, label in [
        (2491, "Sirius"),
        (2326, "Canopus"),
        (5340, "Arcturus"),
        (7001, "Vega"),
        (2061, "Betelgeuse"),
        (1713, "Rigel"),
        (424, "Polaris"),
    ]:
        if hr_id in by_hr:
            s = by_hr[hr_id]
            print(
                f"    HR {hr_id:4d} {label:10s}: V={s[5]:+5.2f} d={s[10]:6.1f}pc "
                f"RGB=({s[6]:.2f},{s[7]:.2f},{s[8]:.2f})"
            )
    return len(stars)


def write_deepsky_catalog_and_attributions(fetched_dso: list[dict], mw_ok: bool) -> None:
    ini_path = OUT_DIR / "deepsky_catalog.ini"
    lines = [
        "# Armored Core: For Answer — WCS-Registered Official Deep-Sky Photography Catalog",
        "# Coordinates are exact ICRS J2000 (RA/Dec in degrees, Position Angle East of North).",
        "",
    ]
    for idx, obj in enumerate(fetched_dso):
        lines.append(f"[dso_{idx}]")
        lines.append(f"id={obj['id']}")
        lines.append(f"name={obj['name']}")
        lines.append(f"file=dso/{obj['filename']}")
        lines.append(f"ra_deg={obj['ra_deg']:.6f}")
        lines.append(f"dec_deg={obj['dec_deg']:.6f}")
        lines.append(f"ang_deg={obj['ang_deg']:.4f}")
        lines.append(f"pa_deg={obj['pa_deg']:.2f}")
        lines.append(f"dist_pc={obj['dist_pc']:.2f}")
        lines.append(f"hdr_gain={obj['hdr_gain']:.3f}")
        lines.append(f"vignette_inner={obj['vignette_inner']:.3f}")
        lines.append(f"vignette_outer={obj['vignette_outer']:.3f}")
        lines.append(f"black_floor={obj['black_floor']:.4f}")
        lines.append(f"license={obj['license']}")
        lines.append(f"credit={obj['credit']}")
        lines.append("")
    ini_path.write_text("\n".join(lines), encoding="utf-8")

    attr_path = OUT_DIR / "ATTRIBUTIONS.txt"
    attr = [
        "Armored Core: For Answer (AC:FA) — Real-Space Skybox Official Data & Photography Attributions",
        "All assets below are Public Domain or Creative Commons Attribution 4.0 International (CC BY 4.0).",
        "No NASA, ESA, ESO, or STScI logos are used, and no agency endorsement is implied.",
        "",
        "1. Star Catalog:",
        "   - Yale Bright Star Catalog, 5th Revised Ed. (Hoffleit & Warren, 1991; CDS Catalog V/50)",
        "     License: Public Domain (NASA Astronomical Data Center / Yale University Observatory)",
        "",
        "2. All-Sky Optical Milky Way Panorama:",
    ]
    if mw_ok:
        attr.append("   - ESO GigaGalaxy Zoom 360-degree Milky Way Panorama (eso0932a)")
        attr.append("     License: CC BY 4.0 (https://creativecommons.org/licenses/by/4.0/)")
        attr.append("     Credit: ESO / S. Brunier (modified: inverse-sRGB linear HDR cubemap resampling)")
    attr.append("")
    attr.append("3. WCS-Registered Official Deep-Sky Photographs:")
    for obj in fetched_dso:
        attr.append(f"   - {obj['name']} ({obj['filename']})")
        attr.append(f"     License: {obj['license']}")
        attr.append(f"     Credit: {obj['credit']} (modified: linear HDR radial vignette compositing)")
    attr_path.write_text("\n".join(attr) + "\n", encoding="utf-8")
    print(f"  Wrote {ini_path.name} ({len(fetched_dso)} objects) and {attr_path.name}")


def main() -> int:
    force = "--force" in sys.argv
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    DSO_DIR.mkdir(parents=True, exist_ok=True)

    print("[1/3] Fetching Yale Bright Star Catalog (V/50, Public Domain)...")
    bsc5_gz = OUT_DIR / "bsc5_v50_catalog.gz"
    res = download_first(BSC5_URLS, bsc5_gz, force=force)
    if not res:
        print("ERROR: Could not fetch Yale BSC5 catalog.", file=sys.stderr)
        return 1
    print(f"  BSC5 archive: {res}")
    parse_and_bake_bsc5(bsc5_gz, OUT_DIR / "bsc5.acfastar")
    # Remove raw .gz once baked to keep config/space_sky clean
    try:
        bsc5_gz.unlink(missing_ok=True)
    except OSError:
        pass

    print("[2/3] Fetching ESO GigaGalaxy Zoom 360 deg Milky Way Panorama (eso0932a, CC BY 4.0)...")
    mw_path = OUT_DIR / "milkyway_eso0932a.jpg"
    mw_res = download_first([u for _, u in MILKYWAY_SOURCES], mw_path, force=force)
    mw_ok = mw_res is not None
    print(f"  Milky Way: {mw_res or 'MISSING (fallback analytic Milky Way will be used)'}")

    print("[3/3] Fetching WCS-registered official NASA/STScI & ESO deep-sky photographs...")
    fetched_dso = []
    for obj in DEEPSKY_OBJECTS:
        dst = DSO_DIR / obj["filename"]
        r = download_first(obj["urls"], dst, force=force)
        print(f"  {obj['id']:18s}: {r or 'SKIPPED'}")
        if r is not None:
            fetched_dso.append(obj)

    write_deepsky_catalog_and_attributions(fetched_dso, mw_ok)
    print("Done! Real-space assets ready in:", OUT_DIR)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
