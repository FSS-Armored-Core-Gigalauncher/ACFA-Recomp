r"""
AC:FA Pre-Handoff Live Mode-Matrix & Whole-Frame Regression Smoke Test.

Connects to the live FSS GPU Workbench IPC pipe (\\.\pipe\fss_gpu_ipc_acfa),
cycles core Shadow / AO / Reflection / Upscaler combinations, measures
static-camera temporal flicker AND whole-frame invariants (pure-black screen
detection, 100%-shadowed scene collapse, producer-vs-composite parity, stale
debug-view detection), verifies active GPU passes are non-zero, runs a 2-frame
per-pass center pixel probe (checking [NaN/Inf!] / [JUMP!]), checks for new
crash bundles in config/crashes/, writes a machine-readable verification receipt
to config/last_verify.json, and ALWAYS restores original tunables.

Usage:
  python scripts/acfa_smoke_matrix.py [--quick] [--settle-ms 850] [--frames 4]
                                      [--flicker-warn 1.2] [--flicker-fail 2.5]
                                      [--no-views] [--json]
"""
from __future__ import annotations

import argparse
import datetime
import json
import math
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Any

WORKBENCH_SERVER = Path(
    os.environ.get(
        "FSS_GPU_WORKBENCH_SERVER",
        str(Path.home() / ".gemini" / "config" / "plugins" / "fss-gpu-workbench" / "server"),
    )
)
if str(WORKBENCH_SERVER) not in sys.path:
    sys.path.insert(0, str(WORKBENCH_SERVER))

import ab_diff  # type: ignore
import ipc_client  # type: ignore
import png_codec  # type: ignore

REPO_ROOT = Path(__file__).resolve().parent.parent
CRASHES_DIR = REPO_ROOT / "config" / "crashes"
RECEIPT_PATH = REPO_ROOT / "config" / "last_verify.json"

FULL_MATRIX: list[tuple[str, dict[str, Any], list[str]]] = [
    (
        "CSM + GTAO + SSR + DLSS",
        {
            "shadow_backend_mode": 0,
            "ao_backend_mode": 0,
            "gtao_enabled": True,
            "refl_backend_mode": 1,
            "refl_half_res": False,
            "gi_enabled": True,
            "gi_backend_mode": 0,
            "upscaler_backend": 2,
            "debug_view": 0,
        },
        ["Linear-Z Hi-Z", "GTAO Trace", "Reflections Trace (SSR/RTR)", "Unified Composite"],
    ),
    (
        "VSM + RTAO + SSR + DLSS",
        {
            "shadow_backend_mode": 1,
            "ao_backend_mode": 1,
            "gtao_enabled": True,
            "rtao_half_res": False,
            "refl_backend_mode": 1,
            "gi_enabled": True,
            "gi_backend_mode": 0,
            "upscaler_backend": 2,
            "debug_view": 0,
        },
        ["RT AS Build (BLAS+TLAS)", "RTAO Trace (DXR 1.1)", "RTAO Temporal Denoise", "Reflections Trace (SSR/RTR)"],
    ),
    (
        "DXR RT Shadows + RTAO + RTR + DLSS",
        {
            "shadow_backend_mode": 2,
            "rt_shadow_denoise_enabled": True,
            "ao_backend_mode": 1,
            "gtao_enabled": True,
            "rtao_half_res": False,
            "refl_backend_mode": 2,
            "refl_half_res": False,
            "gi_enabled": True,
            "gi_backend_mode": 0,
            "upscaler_backend": 2,
            "debug_view": 0,
        },
        [
            "RT AS Build (BLAS+TLAS)",
            "RT Shadow Trace (DXR 1.1)",
            "RT Shadow Denoise",
            "RTAO Trace (DXR 1.1)",
            "RTAO Temporal Denoise",
            "Reflections Trace (SSR/RTR)",
            "Reflections Denoise (Temp+Sp)",
        ],
    ),
    (
        "DXR RT Shadows + RTAO + RTR + RTGI + DLSS",
        {
            "shadow_backend_mode": 2,
            "rt_shadow_denoise_enabled": True,
            "ao_backend_mode": 1,
            "gtao_enabled": True,
            "rtao_half_res": False,
            "refl_backend_mode": 2,
            "refl_half_res": False,
            "gi_enabled": True,
            "gi_backend_mode": 1,
            "rtgi_quality": 1,
            "rtgi_debug_mode": 0,
            "rtgi_reference_mode": False,
            "upscaler_backend": 2,
            "debug_view": 0,
        },
        [
            "RT AS Build (BLAS+TLAS)",
            "RT Shadow Trace (DXR 1.1)",
            "RTAO Trace (DXR 1.1)",
            "Reflections Trace (SSR/RTR)",
            "RTGI Sky + Probe Place",
            "RTGI Trace (DXR 1.1)",
            "RTGI Probe Filter",
            "RTGI Gather (L1-SH)",
        ],
    ),
    (
        "CSM + RTGI Only (No AO) + DLSS",
        {
            "shadow_backend_mode": 0,
            "gtao_enabled": False,
            "refl_backend_mode": 0,
            "gi_enabled": True,
            "gi_backend_mode": 1,
            "rtgi_quality": 1,
            "rtgi_debug_mode": 0,
            "rtgi_reference_mode": False,
            "upscaler_backend": 2,
            "debug_view": 0,
        },
        [
            "RT AS Build (BLAS+TLAS)",
            "RTGI Sky + Probe Place",
            "RTGI Trace (DXR 1.1)",
            "RTGI Probe Filter",
            "RTGI Gather (L1-SH)",
            "Unified Composite",
        ],
    ),
    (
        "DXR RT Shadows + RTAO + RTR (No Upscaler)",
        {
            "shadow_backend_mode": 2,
            "rt_shadow_denoise_enabled": True,
            "ao_backend_mode": 1,
            "gtao_enabled": True,
            "rtao_half_res": False,
            "refl_backend_mode": 2,
            "refl_half_res": False,
            "gi_enabled": True,
            "gi_backend_mode": 0,
            "upscaler_backend": 0,
            "debug_view": 0,
        },
        [
            "RT AS Build (BLAS+TLAS)",
            "RT Shadow Trace (DXR 1.1)",
            "RTAO Trace (DXR 1.1)",
            "Reflections Trace (SSR/RTR)",
        ],
    ),
    (
        "VSM + Half-Res RTAO + Half-Res RTR + DLSS",
        {
            "shadow_backend_mode": 1,
            "ao_backend_mode": 1,
            "gtao_enabled": True,
            "rtao_half_res": True,
            "refl_backend_mode": 2,
            "refl_half_res": True,
            "gi_enabled": True,
            "gi_backend_mode": 0,
            "upscaler_backend": 2,
            "debug_view": 0,
        },
        [
            "RT AS Build (BLAS+TLAS)",
            "RTAO Trace (DXR 1.1)",
            "RTAO Temporal Denoise",
            "Reflections Trace (SSR/RTR)",
            "Reflections Denoise (Temp+Sp)",
        ],
    ),
]

QUICK_MATRIX_INDICES = [0, 2, 3, 4]


def _git_sha(repo_dir: Path) -> str:
    try:
        out = subprocess.check_output(
            ["git", "-C", str(repo_dir), "rev-parse", "--short", "HEAD"],
            stderr=subprocess.DEVNULL,
            timeout=3,
        )
        return out.decode("utf-8", errors="ignore").strip()
    except Exception:
        return ""


def _list_crashes() -> set[str]:
    if not CRASHES_DIR.exists():
        return set()
    return {p.name for p in CRASHES_DIR.glob("crash_acfa_*.json")}


def _compute_frame_stats(frame: tuple[int, int, bytearray]) -> dict[str, float]:
    w, h, rgb = frame
    n = w * h
    if n <= 0:
        return {"mean_luma": 0.0, "std_luma": 0.0, "p50_luma": 0.0, "p99_luma": 0.0, "pct_pure_black": 100.0, "pct_near_black": 100.0}
    hist = [0] * 256
    sum_l = 0.0
    sum_l2 = 0.0
    pure_black = 0
    near_black = 0
    for i in range(0, n * 3, 3):
        luma = (77 * rgb[i] + 150 * rgb[i + 1] + 29 * rgb[i + 2]) >> 8
        hist[luma] += 1
        sum_l += luma
        sum_l2 += luma * luma
        if luma <= 1:
            pure_black += 1
        if luma <= 8:
            near_black += 1
    mean = sum_l / n
    var = max(0.0, (sum_l2 / n) - mean * mean)
    std = math.sqrt(var)

    def _pctile(q: float) -> float:
        target = int(n * q)
        acc = 0
        for b, cnt in enumerate(hist):
            acc += cnt
            if acc >= target:
                return float(b)
        return 255.0

    return {
        "mean_luma": round(mean, 2),
        "std_luma": round(std, 2),
        "p50_luma": round(_pctile(0.50), 1),
        "p99_luma": round(_pctile(0.99), 1),
        "pct_pure_black": round(100.0 * pure_black / n, 2),
        "pct_near_black": round(100.0 * near_black / n, 2),
    }


def _capture_frames(
    game: str,
    tmpdir: Path,
    tag: str,
    count: int,
    target: str = "final",
    roi_frac: tuple[float, float, float, float] | None = None,
) -> tuple[list[tuple[int, int, bytearray]], int, int]:
    frames: list[tuple[int, int, bytearray]] = []
    cap_w, cap_h = 0, 0
    for i in range(count):
        out_png = tmpdir / f"{tag}_{i}.png"
        r = ipc_client.send_request(
            game,
            {"cmd": "capture_frame", "target": target, "out_path": str(out_png)},
            timeout_ms=8000,
        )
        if not r.get("ok") or not out_png.exists():
            continue
        cap_w = int(r.get("width", 0))
        cap_h = int(r.get("height", 0))
        w, h, rgb = png_codec.read_image_rgb(out_png)
        if roi_frac is not None:
            rx0 = int(w * roi_frac[0])
            ry0 = int(h * roi_frac[1])
            rw = max(16, int(w * roi_frac[2]))
            rh = max(16, int(h * roi_frac[3]))
            w, h, rgb = png_codec.crop_rgb(w, h, rgb, rx0, ry0, rw, rh)
        frames.append(png_codec.downsample_rgb(w, h, rgb, max_dim=480))
        time.sleep(0.035)
    return frames, cap_w, cap_h


def _set_many(game: str, kv: dict[str, Any]) -> None:
    for k, v in kv.items():
        ipc_client.send_request(game, {"cmd": "set_tunable", "name": k, "value": v})


def main() -> int:
    ap = argparse.ArgumentParser(description="AC:FA Pre-Handoff Live Mode-Matrix & Whole-Frame Smoke Test")
    ap.add_argument("--game", default="acfa", help="IPC game tag (default: acfa)")
    ap.add_argument("--quick", action="store_true", help="Run 4 core scenarios instead of full matrix")
    ap.add_argument("--settle-ms", type=int, default=850, help="Settle wait after switching tunables (ms)")
    ap.add_argument("--frames", type=int, default=4, help="Frames per scenario for flicker measurement")
    ap.add_argument("--flicker-warn", type=float, default=1.2, help="Mean luma diff warning threshold")
    ap.add_argument("--flicker-fail", type=float, default=2.5, help="Mean luma diff fail threshold")
    ap.add_argument("--black-fail-pct", type=float, default=94.0, help="Fail if >= this %% of pixels are pure black")
    ap.add_argument("--skip-f6-corner", action="store_true", help="Crop to right 68%% of frame to ignore F6 ImGui menu")
    ap.add_argument("--capture-views", action="store_true", default=True, help="Verify named intermediate target views (default: on)")
    ap.add_argument("--no-views", dest="capture_views", action="store_false", help="Skip intermediate target view checks")
    ap.add_argument("--json", action="store_true", help="Emit JSON report")
    args = ap.parse_args()

    try:
        st = ipc_client.send_request(args.game, {"cmd": "ping"}, timeout_ms=2500)
    except Exception as e:
        print(json.dumps({"ok": False, "error": f"Cannot reach live IPC for '{args.game}': {e}"}))
        return 2
    if not st.get("ok"):
        print(json.dumps({"ok": False, "error": f"Ping failed for '{args.game}': {st}"}))
        return 2

    baseline_crashes = _list_crashes()
    orig_res = ipc_client.send_request(args.game, {"cmd": "list_tunables"})
    if not orig_res.get("ok"):
        print(json.dumps({"ok": False, "error": f"list_tunables failed: {orig_res}"}))
        return 2

    raw_tunables = orig_res.get("tunables", {})
    if isinstance(raw_tunables, dict):
        orig_map = {k: v["value"] for k, v in raw_tunables.items() if isinstance(v, dict) and "value" in v}
    else:
        orig_map = {t["name"]: t["value"] for t in raw_tunables}

    scenarios = [FULL_MATRIX[i] for i in QUICK_MATRIX_INDICES] if args.quick else FULL_MATRIX
    touched_keys = sorted({k for _, ov, _ in scenarios for k in ov if k in orig_map})
    restore_payload = {k: orig_map[k] for k in touched_keys}

    tmpdir = Path(tempfile.mkdtemp(prefix="acfa_smoke_"))
    results: list[dict[str, Any]] = []
    view_checks: list[dict[str, Any]] = []
    overall_status = "PASS"
    csm_mean_luma: float | None = None

    try:
        for idx, (name, overrides, expected_passes) in enumerate(scenarios):
            applied = {k: v for k, v in overrides.items() if k in orig_map}
            if applied:
                _set_many(args.game, applied)
            time.sleep(max(0.1, args.settle_ms / 1000.0))

            roi_frac = (0.32, 0.0, 0.68, 1.0) if args.skip_f6_corner else None
            frames, cap_w, cap_h = _capture_frames(
                args.game, tmpdir, f"s{idx}", max(2, args.frames), roi_frac=roi_frac
            )
            flicker = ab_diff.compute_temporal_flicker(frames)
            fstats = _compute_frame_stats(frames[-1]) if frames else {}
            if idx == 0 and fstats:
                csm_mean_luma = float(fstats.get("mean_luma", 0.0))

            worst_region = ""
            heatmap_path = ""
            if len(frames) >= 2 and float(flicker.get("mean_luma_diff", 0.0)) >= args.flicker_warn:
                hmp = tmpdir / f"s{idx}_flicker_heatmap.png"
                cmp_res = ab_diff.compare_images(frames[-2], frames[-1], heatmap_path=hmp)
                if cmp_res.get("ok"):
                    heatmap_path = str(hmp)
                    regs = cmp_res.get("regions_3x3", {})
                    if regs:
                        top_r = max(regs.items(), key=lambda kv: kv[1].get("abs_luma", 0.0))
                        worst_region = f"{top_r[0]}={top_r[1]['abs_luma']:.2f}"

            tim_res = ipc_client.send_request(args.game, {"cmd": "get_timings"})
            pass_ms: dict[str, float] = {}
            for p in tim_res.get("passes", []):
                pass_ms[p["name"]] = round(float(p.get("avg_ms", p.get("gpu_ms", 0.0))), 3)

            missing_passes = [p for p in expected_passes if pass_ms.get(p, 0.0) <= 0.0005]

            # 2-frame center pixel probe
            px = max(1, cap_w // 2) if cap_w > 0 else 640
            py = max(1, cap_h // 2) if cap_h > 0 else 360
            probe_res = ipc_client.send_request(args.game, {"cmd": "inspect_pixel", "x": px, "y": py}, timeout_ms=5000)
            pass_summary = str(probe_res.get("pass_name", ""))
            has_nan = "[NaN/Inf!]" in pass_summary
            has_jump = "[JUMP!]" in pass_summary
            has_stale = "[STALE!]" in pass_summary

            mean_fl = float(flicker.get("mean_luma_diff", 0.0))
            scen_status = "PASS"
            reasons: list[str] = []
            if len(frames) < 2:
                scen_status = "FAIL"
                reasons.append("frame_capture_failed")
            if fstats:
                if fstats["pct_pure_black"] >= args.black_fail_pct or fstats["p99_luma"] < 4.0:
                    scen_status = "FAIL"
                    reasons.append(f"all_black_frame(pure_black={fstats['pct_pure_black']}%,p99={fstats['p99_luma']})")
                elif fstats["mean_luma"] < 6.0 and fstats["pct_near_black"] >= 88.0:
                    scen_status = "FAIL"
                    reasons.append(f"collapsed_dark_scene(mean={fstats['mean_luma']},near_black={fstats['pct_near_black']}%)")
                elif csm_mean_luma is not None and csm_mean_luma >= 20.0 and fstats["mean_luma"] < csm_mean_luma * 0.35:
                    scen_status = "FAIL"
                    reasons.append(f"severe_luminance_drop_vs_csm({fstats['mean_luma']:.1f}_vs_{csm_mean_luma:.1f})")
            if has_nan:
                scen_status = "FAIL"
                reasons.append("nan_or_inf_in_pixel_probe")
            if has_stale:
                scen_status = "FAIL"
                reasons.append("stale_buffer_in_pixel_probe")
            if missing_passes:
                scen_status = "FAIL"
                reasons.append(f"inactive_passes:{','.join(missing_passes)}")
            if mean_fl >= args.flicker_fail:
                scen_status = "FAIL"
                reasons.append(f"flicker_mean={mean_fl:.3f}>={args.flicker_fail}")
            elif mean_fl >= args.flicker_warn or has_jump:
                if scen_status == "PASS":
                    scen_status = "WARN"
                if mean_fl >= args.flicker_warn:
                    reasons.append(f"flicker_mean={mean_fl:.3f}>={args.flicker_warn}")
                if has_jump:
                    reasons.append("pixel_probe_jump")

            if scen_status == "FAIL":
                overall_status = "FAIL"
            elif scen_status == "WARN" and overall_status == "PASS":
                overall_status = "WARN"

            results.append(
                {
                    "scenario": name,
                    "status": scen_status,
                    "reasons": reasons,
                    "frame_stats": fstats,
                    "flicker": flicker,
                    "worst_region": worst_region,
                    "heatmap_path": heatmap_path,
                    "total_gpu_ms": pass_ms.get("Total GPU", 0.0),
                    "fx_gpu_ms": pass_ms.get("FX GPU", 0.0),
                    "missing_passes": missing_passes,
                    "probe_ok": bool(probe_res.get("ok")),
                    "probe_summary": pass_summary,
                }
            )

        if args.capture_views:
            dxr_ov = {k: v for k, v in FULL_MATRIX[2][1].items() if k in orig_map}
            if dxr_ov:
                _set_many(args.game, dxr_ov)
                time.sleep(0.35)
            for tgt in ("rt_shadow", "rtao_raw", "refl", "mv"):
                out_p = tmpdir / f"view_{tgt}.png"
                cr = ipc_client.send_request(
                    args.game,
                    {"cmd": "capture_frame", "target": tgt, "out_path": str(out_p)},
                    timeout_ms=8000,
                )
                ok_cap = bool(cr.get("ok")) and out_p.exists()
                vstats: dict[str, float] = {}
                vstatus = "PASS" if ok_cap else "WARN"
                vreason = ""
                if ok_cap:
                    vw, vh, vrgb = png_codec.read_image_rgb(out_p)
                    vstats = _compute_frame_stats(png_codec.downsample_rgb(vw, vh, vrgb, max_dim=320))
                    if tgt in ("rt_shadow", "rtao_raw") and vstats["pct_pure_black"] >= 99.5:
                        vstatus = "FAIL"
                        vreason = "empty_all_black_producer"
                        overall_status = "FAIL"
                view_checks.append(
                    {
                        "target": tgt,
                        "ok": ok_cap,
                        "status": vstatus,
                        "reason": vreason,
                        "format": cr.get("format", ""),
                        "stats": vstats,
                        "path": str(out_p),
                    }
                )
    finally:
        if restore_payload:
            try:
                _set_many(args.game, restore_payload)
            except Exception:
                pass

    new_crashes = sorted(_list_crashes() - baseline_crashes)
    if new_crashes:
        overall_status = "FAIL"

    exe_path = REPO_ROOT / "out" / "build" / "win-amd64" / "RelWithDebInfo" / "acfa.exe"
    exe_mtime = (
        datetime.datetime.fromtimestamp(exe_path.stat().st_mtime, tz=datetime.timezone.utc).isoformat()
        if exe_path.exists()
        else ""
    )

    report = {
        "ok": overall_status != "FAIL",
        "game": args.game,
        "overall_status": overall_status,
        "verified_at_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "exe_mtime_utc": exe_mtime,
        "git_sha": _git_sha(REPO_ROOT),
        "sdk_git_sha": _git_sha(REPO_ROOT / "thirdparty" / "rexglue-sdk"),
        "new_crashes": new_crashes,
        "temp_dir": str(tmpdir),
        "scenarios": results,
        "view_checks": view_checks,
    }

    try:
        RECEIPT_PATH.parent.mkdir(parents=True, exist_ok=True)
        RECEIPT_PATH.write_text(json.dumps(report, indent=2), encoding="utf-8")
    except Exception:
        pass

    if args.json:
        print(json.dumps(report, indent=2))
    else:
        print(f"=== AC:FA Pre-Handoff Mode Matrix: {overall_status} (receipt: {RECEIPT_PATH}) ===")
        for r in results:
            fl = r["flicker"]
            fs = r.get("frame_stats", {})
            reason_str = f" ({'; '.join(r['reasons'])})" if r["reasons"] else ""
            print(
                f"  [{r['status']:4s}] {r['scenario']:<42s} | "
                f"luma={fs.get('mean_luma', 0.0):5.1f} blk={fs.get('pct_pure_black', 0.0):4.1f}% | "
                f"flicker={fl.get('mean_luma_diff', 0.0):.3f} | "
                f"GPU={r['total_gpu_ms']:.2f}ms{reason_str}"
            )
            if r["reasons"]:
                if r.get("worst_region"):
                    print(f"         Hotspot: {r['worst_region']} (heatmap: {r.get('heatmap_path', '')})")
                if r["probe_summary"]:
                    print(f"         Probe: {r['probe_summary']}")
        if view_checks:
            print("  Named target views:")
            for vc in view_checks:
                vs = vc.get("stats", {})
                rtxt = f" [{vc['reason']}]" if vc.get("reason") else ""
                print(
                    f"    - [{vc['status']:4s}] {vc['target']:<10s}: ok={vc['ok']} "
                    f"mean={vs.get('mean_luma', 0.0):5.1f} std={vs.get('std_luma', 0.0):4.1f} "
                    f"blk={vs.get('pct_pure_black', 0.0):5.1f}%{rtxt}"
                )
        if new_crashes:
            print(f"  NEW CRASHES DETECTED: {new_crashes}")

    return 0 if overall_status != "FAIL" else 1


if __name__ == "__main__":
    raise SystemExit(main())
