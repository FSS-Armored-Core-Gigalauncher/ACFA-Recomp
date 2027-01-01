#!/usr/bin/env python3
"""
FTLC-inspired `--diff-opt` Differential Optimization Oracle for Clang/ReXGlue.

Compiles one or more C/C++ sources twice into a temporary directory — once at `-O0`
(optionally with UBSan) and once at `-O3` (or `-O2` with ReXGlue flags like
`-march=x86-64-v3 -fno-strict-aliasing`) — runs both executables with identical inputs,
and compares `(returncode, stdout, stderr)` byte-for-byte.

A divergence between `-O0` and `-O3` immediately exposes undefined behavior or
miscompilation before it reaches release builds.

Zero external dependencies (Python 3.12+ stdlib only).
"""
from __future__ import annotations

import argparse
import difflib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Any

# Reuse the VS/LLVM environment resolver from clang_facts.py
TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))
from clang_facts import _find_vs_env


def run_diff_opt(
    sources: list[str],
    *,
    opt_a: str = "O0",
    opt_b: str = "O3",
    std: str = "c++23",
    include_dirs: list[str] | None = None,
    defines: list[str] | None = None,
    extra_flags: list[str] | None = None,
    extra_a: list[str] | None = None,
    extra_b: list[str] | None = None,
    prog_args: list[str] | None = None,
    stdin_bytes: bytes = b"",
    timeout_sec: float = 30.0,
    rexglue_flags: bool = False,
) -> dict[str, Any]:
    repo_root = TOOLS_DIR.parent
    env = _find_vs_env(repo_root)
    clang = shutil.which("clang++", path=env.get("PATH"))
    if not clang:
        return {"ok": False, "error": "clang++ not found in tools/llvm-22/bin or PATH"}

    common = [f"-std={std}"]
    for inc in (include_dirs or []):
        common.extend(["-I", inc])
    for d in (defines or []):
        common.extend(["-D", d])
    if rexglue_flags:
        common.extend(["-fno-strict-aliasing", "-ffp-model=strict", "-fno-char8_t", "-march=x86-64-v3"])
    common.extend(extra_flags or [])

    with tempfile.TemporaryDirectory(prefix="ftlc_diff_opt_") as td:
        tdir = Path(td)
        exe_a = tdir / f"prog_{opt_a}.exe"
        exe_b = tdir / f"prog_{opt_b}.exe"

        cmd_a = [clang, f"-{opt_a}", *common, *(extra_a or []), *sources, "-o", str(exe_a)]
        cmd_b = [clang, f"-{opt_b}", *common, *(extra_b or []), *sources, "-o", str(exe_b)]

        ta0 = time.perf_counter()
        ca = subprocess.run(cmd_a, env=env, capture_output=True, text=True, timeout=120)
        compile_a_ms = round((time.perf_counter() - ta0) * 1000.0, 2)
        if ca.returncode != 0:
            return {
                "ok": False,
                "stage": f"compile_{opt_a}",
                "returncode": ca.returncode,
                "stderr": (ca.stderr or ca.stdout)[:2000],
            }

        tb0 = time.perf_counter()
        cb = subprocess.run(cmd_b, env=env, capture_output=True, text=True, timeout=120)
        compile_b_ms = round((time.perf_counter() - tb0) * 1000.0, 2)
        if cb.returncode != 0:
            return {
                "ok": False,
                "stage": f"compile_{opt_b}",
                "returncode": cb.returncode,
                "stderr": (cb.stderr or cb.stdout)[:2000],
            }

        ra0 = time.perf_counter()
        ra = subprocess.run(
            [str(exe_a), *(prog_args or [])],
            input=stdin_bytes,
            capture_output=True,
            timeout=timeout_sec,
        )
        run_a_ms = round((time.perf_counter() - ra0) * 1000.0, 2)

        rb0 = time.perf_counter()
        rb = subprocess.run(
            [str(exe_b), *(prog_args or [])],
            input=stdin_bytes,
            capture_output=True,
            timeout=timeout_sec,
        )
        run_b_ms = round((time.perf_counter() - rb0) * 1000.0, 2)

        same_rc = ra.returncode == rb.returncode
        same_stdout = ra.stdout == rb.stdout
        same_stderr = ra.stderr == rb.stderr
        matched = same_rc and same_stdout and same_stderr

        out: dict[str, Any] = {
            "ok": matched,
            "matched": matched,
            "opt_a": opt_a,
            "opt_b": opt_b,
            "compile_a_ms": compile_a_ms,
            "compile_b_ms": compile_b_ms,
            "run_a_ms": run_a_ms,
            "run_b_ms": run_b_ms,
            "speedup": round(run_a_ms / max(run_b_ms, 0.01), 2),
            "rc_a": ra.returncode,
            "rc_b": rb.returncode,
            "same_rc": same_rc,
            "same_stdout": same_stdout,
            "same_stderr": same_stderr,
        }
        if not same_stdout:
            out["stdout_diff"] = "".join(
                difflib.unified_diff(
                    ra.stdout.decode("utf-8", errors="replace").splitlines(keepends=True),
                    rb.stdout.decode("utf-8", errors="replace").splitlines(keepends=True),
                    fromfile=f"stdout (-{opt_a})",
                    tofile=f"stdout (-{opt_b})",
                )
            )[:4000]
        if not same_stderr:
            out["stderr_diff"] = "".join(
                difflib.unified_diff(
                    ra.stderr.decode("utf-8", errors="replace").splitlines(keepends=True),
                    rb.stderr.decode("utf-8", errors="replace").splitlines(keepends=True),
                    fromfile=f"stderr (-{opt_a})",
                    tofile=f"stderr (-{opt_b})",
                )
            )[:4000]
        return out


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        prog="diff_opt",
        description="FTLC-style --diff-opt: run a C/C++ program at -O0 vs -O3 and diff outputs to catch UB",
    )
    ap.add_argument("sources", nargs="+", help="C/C++ source files to compile and compare")
    ap.add_argument("--opt-a", default="O0", help="Baseline optimization level (default: O0)")
    ap.add_argument("--opt-b", default="O3", help="Optimized level to compare against (default: O3)")
    ap.add_argument("--std", default="c++23", help="Language standard (default: c++23)")
    ap.add_argument("-I", "--include", action="append", default=[], help="Include directory (repeatable)")
    ap.add_argument("-D", "--define", action="append", default=[], help="Preprocessor macro (repeatable)")
    ap.add_argument("--flag", action="append", default=[], help="Extra flag passed to both builds")
    ap.add_argument("--flag-a", action="append", default=[], help="Extra flag passed only to opt-a build")
    ap.add_argument("--flag-b", action="append", default=[], help="Extra flag passed only to opt-b build")
    ap.add_argument("--rexglue-flags", action="store_true", help="Include ReXGlue PPC flags (-fno-strict-aliasing -ffp-model=strict -march=x86-64-v3)")
    ap.add_argument("--arg", action="append", default=[], help="Runtime CLI argument for the test binary (repeatable)")
    ap.add_argument("--timeout", type=float, default=30.0, help="Per-run timeout in seconds")
    ap.add_argument("--json", action="store_true", help="Print structured JSON result")

    args = ap.parse_args(argv)
    res = run_diff_opt(
        args.sources,
        opt_a=args.opt_a,
        opt_b=args.opt_b,
        std=args.std,
        include_dirs=args.include,
        defines=args.define,
        extra_flags=args.flag,
        extra_a=args.flag_a,
        extra_b=args.flag_b,
        prog_args=args.arg,
        timeout_sec=args.timeout,
        rexglue_flags=args.rexglue_flags,
    )

    if args.json:
        print(json.dumps(res, indent=2))
    else:
        if res.get("ok"):
            print(
                f"[diff_opt] MATCH (-{res['opt_a']} vs -{res['opt_b']}): "
                f"rc={res['rc_a']} | "
                f"run {res['run_a_ms']}ms vs {res['run_b_ms']}ms ({res['speedup']}x) | "
                f"compile {res['compile_a_ms']}ms vs {res['compile_b_ms']}ms"
            )
        elif "error" in res or "stage" in res:
            print(f"[diff_opt] BUILD ERROR ({res.get('stage', 'init')}): {res.get('error') or res.get('stderr')}", file=sys.stderr)
        else:
            print(
                f"[diff_opt] DIVERGENCE (-{res['opt_a']} vs -{res['opt_b']}): "
                f"rc=({res['rc_a']} vs {res['rc_b']}) stdout_same={res['same_stdout']} stderr_same={res['same_stderr']}",
                file=sys.stderr,
            )
            if res.get("stdout_diff"):
                print(res["stdout_diff"], file=sys.stderr)
            if res.get("stderr_diff"):
                print(res["stderr_diff"], file=sys.stderr)
    return 0 if res.get("ok") else 1


if __name__ == "__main__":
    raise SystemExit(main())
