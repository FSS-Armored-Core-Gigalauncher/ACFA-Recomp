#!/usr/bin/env python3
"""
FTLC-inspired Optimization Facts (`--facts=facts.json`) Distiller for Clang/LLVM.

Parses Clang `-fsave-optimization-record=yaml` files — or replays entries directly
from `compile_commands.json` into a temp scratch directory — and distills them into
a compact, agent-friendly `facts.json` schema modeled on FTLC's `src/driver/facts.cpp`:
  - Per-function inlined calls & refused inline calls with exact cost/reason strings
  - Loop & SLP vectorization successes and exact refusal reasons
  - Stack frame size / instruction count analysis remarks (when emitted by LLVM)

Zero external dependencies (Python 3.12+ stdlib only).
"""
from __future__ import annotations

import argparse
import glob
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Any


def _find_vs_env(repo_root: Path) -> dict[str, str]:
    """Build an environment dict matching scripts/build.ps1 (LLVM 22 + VS/WinSDK)."""
    env = dict(os.environ)
    llvm_bin = repo_root / "tools" / "llvm-22" / "bin"
    extra_path: list[str] = []
    if llvm_bin.is_dir():
        extra_path.append(str(llvm_bin))

    vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / (
        r"Microsoft Visual Studio\Installer\vswhere.exe"
    )
    vs_root: Path | None = None
    if vswhere.exists():
        try:
            out = subprocess.check_output(
                [
                    str(vswhere),
                    "-latest",
                    "-products",
                    "*",
                    "-requires",
                    "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                    "-property",
                    "installationPath",
                ],
                text=True,
                timeout=10,
            ).strip()
            if out:
                vs_root = Path(out.splitlines()[0].strip())
        except Exception:
            pass

    if vs_root and vs_root.is_dir():
        msvc_dirs = sorted((vs_root / "VC" / "Tools" / "MSVC").glob("*"), reverse=True)
        msvc_dir = next((d for d in msvc_dirs if d.is_dir()), None)
        win_sdk_root = Path(r"C:\Program Files (x86)\Windows Kits\10")
        sdk_ver_dir = None
        if (win_sdk_root / "Include").is_dir():
            for d in sorted((win_sdk_root / "Include").glob("*"), reverse=True):
                if (d / "ucrt" / "stdio.h").exists():
                    sdk_ver_dir = d
                    break
        if msvc_dir and sdk_ver_dir:
            ver = sdk_ver_dir.name
            inc_root = win_sdk_root / "Include" / ver
            lib_root = win_sdk_root / "Lib" / ver
            env["INCLUDE"] = ";".join([
                str(msvc_dir / "include"),
                str(inc_root / "ucrt"),
                str(inc_root / "shared"),
                str(inc_root / "um"),
                str(inc_root / "winrt"),
                str(inc_root / "cppwinrt"),
            ])
            env["LIB"] = ";".join([
                str(msvc_dir / "lib" / "x64"),
                str(lib_root / "ucrt" / "x64"),
                str(lib_root / "um" / "x64"),
            ])
            extra_path.append(str(msvc_dir / "bin" / "Hostx64" / "x64"))
            extra_path.append(str(win_sdk_root / "bin" / ver / "x64"))

    if extra_path:
        env["PATH"] = ";".join(extra_path) + ";" + env.get("PATH", "")
    return env


def _unquote(val: str) -> str:
    val = val.strip()
    if len(val) >= 2 and ((val[0] == "'" and val[-1] == "'") or (val[0] == '"' and val[-1] == '"')):
        return val[1:-1].replace("''", "'")
    return val


def parse_clang_opt_yaml(yaml_text: str) -> list[dict[str, Any]]:
    """Lightweight stdlib parser for Clang `-fsave-optimization-record=yaml` streams."""
    records: list[dict[str, Any]] = []
    cur: dict[str, Any] | None = None
    in_args = False
    cur_arg: dict[str, Any] | None = None

    for raw_line in yaml_text.splitlines():
        line = raw_line.rstrip("\r\n")
        if not line or line.lstrip().startswith("#"):
            continue

        if line.startswith("--- !"):
            if cur is not None:
                records.append(cur)
            kind = line[5:].strip()
            cur = {
                "Kind": kind,
                "Pass": "",
                "Name": "",
                "Function": "",
                "DebugLoc": {},
                "Hotness": None,
                "Args": [],
            }
            in_args = False
            cur_arg = None
            continue

        if line == "...":
            if cur is not None:
                records.append(cur)
                cur = None
            in_args = False
            cur_arg = None
            continue

        if cur is None:
            continue

        if line.startswith("Args:"):
            in_args = True
            cur_arg = None
            continue

        if in_args:
            if line.startswith("  - "):
                rest = line[4:].strip()
                cur_arg = {}
                cur["Args"].append(cur_arg)
                cur.pop("_arg_debugloc", None)
                if ":" in rest:
                    k, v = rest.split(":", 1)
                    cur_arg[k.strip()] = _unquote(v)
            elif line.startswith("    ") and cur_arg is not None:
                rest = line.strip()
                if cur.get("_arg_debugloc"):
                    if "}" in rest:
                        cur.pop("_arg_debugloc", None)
                    continue
                if rest.startswith("DebugLoc:"):
                    if "}" not in rest:
                        cur["_arg_debugloc"] = True
                    continue
                if ":" in rest:
                    k, v = rest.split(":", 1)
                    cur_arg[k.strip()] = _unquote(v)
            else:
                in_args = False
                cur.pop("_arg_debugloc", None)

        if not in_args:
            if line.startswith("DebugLoc:") or (cur.get("_in_debugloc") and not line.startswith("---")):
                buf = (cur.get("_debugloc_buf", "") + " " + line).strip()
                cur["_debugloc_buf"] = buf
                if "}" in line:
                    m_f = re.search(r"File:\s*('([^']*)'|\"([^\"]*)\"|[^,}]+)", buf)
                    m_l = re.search(r"Line:\s*(\d+)", buf)
                    m_c = re.search(r"Column:\s*(\d+)", buf)
                    cur["DebugLoc"] = {
                        "File": _unquote(m_f.group(1)) if m_f else "",
                        "Line": int(m_l.group(1)) if m_l else 0,
                        "Column": int(m_c.group(1)) if m_c else 0,
                    }
                    cur.pop("_in_debugloc", None)
                    cur.pop("_debugloc_buf", None)
                else:
                    cur["_in_debugloc"] = True
            elif ":" in line and not line.startswith(" "):
                k, v = line.split(":", 1)
                k = k.strip()
                v_s = _unquote(v)
                if k == "Hotness":
                    try:
                        cur["Hotness"] = int(v_s)
                    except ValueError:
                        cur["Hotness"] = v_s
                else:
                    cur[k] = v_s

    if cur is not None:
        records.append(cur)
    return records


def _format_args_message(args: list[dict[str, Any]]) -> str:
    parts: list[str] = []
    for item in args:
        for k, v in item.items():
            if k == "DebugLoc":
                continue
            parts.append(str(v))
    return "".join(parts).strip()


def _arg_value(args: list[dict[str, Any]], key: str) -> str | None:
    for item in args:
        if key in item:
            return str(item[key])
    return None


def distill_remarks_to_facts(
    records: list[dict[str, Any]],
    source_label: str = "",
) -> dict[str, Any]:
    """Distill Clang YAML opt-records into FTLC-style `facts.json`."""
    funcs: dict[str, dict[str, Any]] = {}

    def get_fn(name: str, loc: dict[str, Any]) -> dict[str, Any]:
        fn = funcs.get(name)
        if fn is None:
            f = loc.get("File") or source_label
            ln = int(loc.get("Line") or 0)
            fn = {
                "name": name,
                "at": f"{f}:{ln}" if f else f":{ln}",
                "inlined": [],
                "calls_not_inlined": [],
                "loops_vectorized": [],
                "loops_not_vectorized": [],
                "slp_vectorized": 0,
                "slp_missed": [],
                "stack_bytes": None,
                "instruction_count": None,
                "other_missed": [],
            }
            funcs[name] = fn
        return fn

    totals = {
        "remarks": len(records),
        "inlined": 0,
        "not_inlined": 0,
        "loops_vectorized": 0,
        "loops_not_vectorized": 0,
        "slp_vectorized": 0,
        "slp_missed": 0,
    }

    for rec in records:
        kind = str(rec.get("Kind", ""))
        rpass = str(rec.get("Pass", ""))
        rname = str(rec.get("Name", ""))
        fname = str(rec.get("Function", "") or "<unknown>")
        loc = rec.get("DebugLoc") or {}
        line_no = int(loc.get("Line") or 0)
        args = rec.get("Args") or []
        msg = _format_args_message(args)
        fn = get_fn(fname, loc)

        if rpass == "inline":
            callee = _arg_value(args, "Callee") or ""
            if kind == "Passed":
                entry: dict[str, Any] = {"callee": callee, "line": line_no}
                cost = _arg_value(args, "Cost")
                thresh = _arg_value(args, "Threshold")
                if cost is not None:
                    entry["cost"] = cost
                if thresh is not None:
                    entry["threshold"] = thresh
                fn["inlined"].append(entry)
                totals["inlined"] += 1
            elif kind == "Missed":
                fn["calls_not_inlined"].append({
                    "callee": callee,
                    "line": line_no,
                    "reason_code": rname,
                    "why": _arg_value(args, "Reason") or msg,
                })
                totals["not_inlined"] += 1
        elif rpass == "loop-vectorize":
            if kind == "Passed":
                fn["loops_vectorized"].append({
                    "line": line_no,
                    "vf": _arg_value(args, "VectorizationFactor"),
                    "interleave": _arg_value(args, "InterleaveCount"),
                    "summary": msg,
                })
                totals["loops_vectorized"] += 1
            elif kind == "Missed":
                fn["loops_not_vectorized"].append({
                    "line": line_no,
                    "reason_code": rname,
                    "why": msg,
                })
                totals["loops_not_vectorized"] += 1
        elif rpass == "slp-vectorizer":
            if kind == "Passed":
                fn["slp_vectorized"] += 1
                totals["slp_vectorized"] += 1
            elif kind == "Missed":
                fn["slp_missed"].append({"line": line_no, "reason_code": rname, "why": msg})
                totals["slp_missed"] += 1
        elif rpass == "prologepilog" and rname == "StackSize":
            sb = _arg_value(args, "NumStackBytes")
            if sb is not None and sb.isdigit():
                fn["stack_bytes"] = int(sb)
        elif rpass == "asm-printer" and rname == "InstructionCount":
            ic = _arg_value(args, "NumInstructions")
            if ic is not None and ic.isdigit():
                fn["instruction_count"] = int(ic)
        elif kind == "Missed":
            fn["other_missed"].append({
                "pass": rpass,
                "name": rname,
                "line": line_no,
                "why": msg,
            })

    # Rank functions by missed optimization hotspots descending, then name
    fn_list = sorted(
        funcs.values(),
        key=lambda f: (
            -(len(f["loops_not_vectorized"]) * 3 + len(f["calls_not_inlined"]) + len(f["slp_missed"])),
            f["name"],
        ),
    )
    return {
        "ftlc_clang_facts": 1,
        "source": source_label,
        "summary": {
            "function_count": len(fn_list),
            **totals,
        },
        "functions": fn_list,
    }


def _load_compdb_from_ninja(build_dir: Path, config: str, repo_root: Path) -> list[dict[str, Any]]:
    env = _find_vs_env(repo_root)
    ninja = shutil.which("ninja", path=env.get("PATH"))
    if not ninja:
        # Also look inside VS CMake Ninja folder
        vswhere = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / (
            r"Microsoft Visual Studio\Installer\vswhere.exe"
        )
        if vswhere.exists():
            try:
                vs = subprocess.check_output(
                    [str(vswhere), "-latest", "-products", "*", "-property", "installationPath"],
                    text=True,
                    timeout=10,
                ).strip().splitlines()[0].strip()
                cand = Path(vs) / "Common7" / "IDE" / "CommonExtensions" / "Microsoft" / "CMake" / "Ninja" / "ninja.exe"
                if cand.exists():
                    ninja = str(cand)
            except Exception:
                pass
    if not ninja:
        raise SystemExit("[clang_facts] ninja executable not found")
    ninja_file = build_dir / f"build-{config}.ninja"
    cmd = [ninja, "-C", str(build_dir)]
    if ninja_file.exists():
        cmd += ["-f", ninja_file.name]
    cmd += ["-t", "compdb"]
    raw = subprocess.check_output(cmd, env=env, text=True, timeout=30)
    entries = json.loads(raw)
    if config:
        cfg_entries = [
            e for e in entries
            if (f'CMAKE_INTDIR=\\"{config}\\"' in str(e.get("command", "")))
            or (f'CMAKE_INTDIR="{config}"' in str(e.get("command", "")))
            or (f"/{config}/" in str(e.get("output", "")).replace("\\", "/"))
        ]
        if cfg_entries:
            return cfg_entries
    return entries


def _split_cmdline(cmd_str: str) -> list[str]:
    """Split a Ninja/CMake command line accurately on Windows (handles -I\"path with spaces\")."""
    if os.name == "nt":
        import ctypes
        from ctypes import wintypes

        CommandLineToArgvW = ctypes.windll.shell32.CommandLineToArgvW
        CommandLineToArgvW.argtypes = [wintypes.LPCWSTR, ctypes.POINTER(ctypes.c_int)]
        CommandLineToArgvW.restype = ctypes.POINTER(wintypes.LPWSTR)
        LocalFree = ctypes.windll.kernel32.LocalFree
        LocalFree.argtypes = [wintypes.HLOCAL]
        argc = ctypes.c_int(0)
        argv_ptr = CommandLineToArgvW(cmd_str, ctypes.byref(argc))
        if argv_ptr:
            try:
                return [argv_ptr[i] for i in range(argc.value)]
            finally:
                LocalFree(argv_ptr)
    return shlex.split(cmd_str)


def _replay_entries(
    entries: list[dict[str, Any]],
    fallback_dir: Path,
    pattern: str,
    repo_root: Path,
    max_files: int,
    passes_regex: str | None,
) -> list[dict[str, Any]]:
    rx = re.compile(pattern, re.IGNORECASE)
    matched = [e for e in entries if rx.search(str(e.get("file", "")))]
    if not matched:
        raise SystemExit(f"[clang_facts] No compilation database entries match '{pattern}'")
    if max_files > 0:
        matched = matched[:max_files]

    env = _find_vs_env(repo_root)
    all_records: list[dict[str, Any]] = []

    with tempfile.TemporaryDirectory(prefix="clang_facts_") as td:
        tdir = Path(td)
        for idx, entry in enumerate(matched):
            src_file = str(entry["file"])
            workdir = str(entry.get("directory") or fallback_dir)
            cmd_str = entry.get("command")
            if cmd_str:
                argv = _split_cmdline(cmd_str)
            else:
                argv = list(entry.get("arguments") or [])

            # Redirect -o output to scratch dir so real build tree is untouched
            out_obj = tdir / f"tu_{idx}.obj"
            opt_yaml = tdir / f"tu_{idx}.opt.yaml"
            cleaned: list[str] = []
            skip_next = False
            for tok in argv:
                if skip_next:
                    skip_next = False
                    continue
                if tok in ("-o", "-MF"):
                    skip_next = True
                    continue
                if tok in ("-MD", "-MMD"):
                    continue
                if tok.startswith("-o") and len(tok) > 2:
                    continue
                cleaned.append(tok)

            cleaned.extend([
                "-o", str(out_obj),
                "-fsave-optimization-record=yaml",
                f"-foptimization-record-file={opt_yaml}",
            ])
            if passes_regex:
                cleaned.append(f"-foptimization-record-passes={passes_regex}")

            proc = subprocess.run(cleaned, cwd=workdir, env=env, capture_output=True, text=True, timeout=180)
            if proc.returncode != 0:
                print(
                    f"[clang_facts] WARN: compile failed for {src_file} (rc={proc.returncode}):\n"
                    + (proc.stderr or proc.stdout)[:800],
                    file=sys.stderr,
                )
                continue
            if opt_yaml.exists():
                all_records.extend(parse_clang_opt_yaml(opt_yaml.read_text(encoding="utf-8", errors="replace")))

    return all_records


def _compile_standalone_for_facts(
    src_path: Path,
    repo_root: Path,
    opt_level: str,
    extra_flags: list[str],
    passes_regex: str | None,
) -> list[dict[str, Any]]:
    env = _find_vs_env(repo_root)
    clang = shutil.which("clang++", path=env.get("PATH"))
    if not clang:
        raise SystemExit("[clang_facts] clang++ not found (expected in tools/llvm-22/bin or PATH)")

    with tempfile.TemporaryDirectory(prefix="clang_facts_sa_") as td:
        tdir = Path(td)
        out_obj = tdir / "out.obj"
        opt_yaml = tdir / "out.opt.yaml"
        cmd = [
            clang,
            "-std=c++23",
            f"-{opt_level}",
            "-gline-tables-only",
            "-c",
            str(src_path),
            "-o",
            str(out_obj),
            "-fsave-optimization-record=yaml",
            f"-foptimization-record-file={opt_yaml}",
            *extra_flags,
        ]
        if passes_regex:
            cmd.append(f"-foptimization-record-passes={passes_regex}")
        proc = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=120)
        if proc.returncode != 0:
            raise SystemExit(f"[clang_facts] clang++ failed:\n{proc.stderr}\n{proc.stdout}")
        if not opt_yaml.exists():
            return []
        return parse_clang_opt_yaml(opt_yaml.read_text(encoding="utf-8", errors="replace"))


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        prog="clang_facts",
        description="Distill Clang optimization remarks into FTLC-style facts.json",
    )
    src_grp = ap.add_mutually_exclusive_group(required=True)
    src_grp.add_argument("--yaml", help="Path to an existing .opt.yaml file or directory of .opt.yaml files")
    src_grp.add_argument("--compile-commands", help="Path to compile_commands.json to replay matching TUs")
    src_grp.add_argument("--ninja-dir", help="Path to a Ninja build dir (queries `ninja -t compdb` automatically)")
    src_grp.add_argument("--src", help="Standalone C/C++ source file to compile with -fsave-optimization-record")

    ap.add_argument("--config", default="RelWithDebInfo", help="Ninja Multi-Config name for --ninja-dir (default: RelWithDebInfo)")
    ap.add_argument("--filter", default=".*", help="Regex filter on file path for --compile-commands / --ninja-dir")
    ap.add_argument("--max-files", type=int, default=4, help="Max TUs to replay from compile_commands.json (0=all)")
    ap.add_argument("--opt", default="O2", help="Optimization level for --src mode (default: O2)")
    ap.add_argument("--passes", default="", help="Optional -foptimization-record-passes regex (e.g. 'inline|loop-vectorize|slp')")
    ap.add_argument("--flag", action="append", default=[], help="Extra clang++ flag for --src mode (repeatable)")
    ap.add_argument("-o", "--out", help="Output path for facts.json (prints summary to stdout)")
    ap.add_argument("--top", type=int, default=12, help="Number of top hotspot functions to print in summary")
    ap.add_argument("--quiet", action="store_true", help="Suppress human-readable stdout summary")

    args = ap.parse_args(argv)
    repo_root = Path(__file__).resolve().parent.parent
    t0 = time.perf_counter()

    records: list[dict[str, Any]] = []
    label = ""
    if args.yaml:
        yp = Path(args.yaml)
        label = str(yp)
        files = sorted(yp.glob("*.opt.yaml")) if yp.is_dir() else [yp]
        for f in files:
            records.extend(parse_clang_opt_yaml(f.read_text(encoding="utf-8", errors="replace")))
    elif args.compile_commands:
        cc = Path(args.compile_commands)
        label = f"{cc} ({args.filter})"
        entries = json.loads(cc.read_text(encoding="utf-8"))
        records = _replay_entries(entries, cc.parent, args.filter, repo_root, args.max_files, args.passes or None)
    elif args.ninja_dir:
        nd = Path(args.ninja_dir)
        label = f"{nd}[{args.config}] ({args.filter})"
        entries = _load_compdb_from_ninja(nd, args.config, repo_root)
        records = _replay_entries(entries, nd, args.filter, repo_root, args.max_files, args.passes or None)
    else:
        sp = Path(args.src)
        label = str(sp)
        records = _compile_standalone_for_facts(sp, repo_root, args.opt, args.flag, args.passes or None)

    facts = distill_remarks_to_facts(records, source_label=label)
    facts["elapsed_ms"] = round((time.perf_counter() - t0) * 1000.0, 2)

    if args.out:
        op = Path(args.out)
        op.parent.mkdir(parents=True, exist_ok=True)
        op.write_text(json.dumps(facts, indent=2) + "\n", encoding="utf-8")

    if not args.quiet:
        s = facts["summary"]
        print(
            f"[clang_facts] {s['function_count']} functions | "
            f"inlined={s['inlined']} refused={s['not_inlined']} | "
            f"loops_vec={s['loops_vectorized']} missed={s['loops_not_vectorized']} | "
            f"slp_vec={s['slp_vectorized']} missed={s['slp_missed']} "
            f"({facts['elapsed_ms']}ms)"
        )
        for fn in facts["functions"][: args.top]:
            ni = len(fn["calls_not_inlined"])
            lv = len(fn["loops_vectorized"])
            lm = len(fn["loops_not_vectorized"])
            if ni == 0 and lv == 0 and lm == 0 and fn["slp_vectorized"] == 0 and not fn["inlined"]:
                continue
            print(
                f"  - {fn['name']} ({fn['at']}): "
                f"inlined={len(fn['inlined'])}, not_inlined={ni}, "
                f"loops_vec={lv}, loops_missed={lm}, slp={fn['slp_vectorized']}"
            )
            for m in fn["loops_not_vectorized"][:2]:
                print(f"      loop@{m['line']}: {m['why']}")
            for m in fn["calls_not_inlined"][:2]:
                print(f"      call@{m['line']} ({m['callee']}): {m['why']}")
        if not args.out:
            print(json.dumps(facts, indent=2))

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
