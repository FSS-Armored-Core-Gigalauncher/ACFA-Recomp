# Armored Core: For Answer — Native PC Port (ReXGlue)

An unofficial native Windows x64 static recompilation port of **Armored Core: For Answer** (Xbox 360), built on [ReXGlue SDK v0.15.0](https://github.com/rexglue/rexglue-sdk) with a standalone Windows launcher, Direct ISO Mounting, optional ISO extraction, and optional DirectX 12 raster & DXR 1.1 ray-traced rendering enhancements.

> **Legal Notice — No Game Files Included:**  
> This repository and its releases contain **zero** copyrighted *Armored Core: For Answer* assets, disc images, executables (`default.xex`), audio, movies, textures, models, or official promotional artwork. You must supply your own legally obtained Xbox 360 `.iso` / `.xiso` disc image or extracted game folder containing `default.xex`.

---

## Features

> **All Enhancements Are Optional & Live-Toggleable:** Every visual, upscaling, low-latency, LOD, and post-processing enhancement is completely optional and can be toggled or tuned live in-game at any time via the **`F6`** overlay (persisted in `acfa_f6_settings.ini`). Purists can disable any or all visual enhancements to keep the original Xbox 360 presentation while still benefiting from the native PC port and performance upgrades.

### Core Port, Engine & Performance
- **Native 60 FPS x64 Executable** — Statically recompiled from PowerPC using ReXGlue SDK v0.15.0 with zero gameplay changes (DirectX 12 default backend; Vulkan 1.2+ backend included).
- **Modernized D3D12 Rendering Pipeline** — Single-tile rendering (collapses Xbox 360 2-tile predication into a single pass), host-to-host resolve bypass, asynchronous `D3D12 Replay` thread, smart resolve readback, host Z-prepass, and a decoupled 8x8 compute screen-space shadow mask.
- **Persistent & Offline Shader Precompilation (`acfa_shader_compiler.exe`)** — D3D12 `ID3D12PipelineLibrary` disk cache plus an offline DX12 PSO precompiler (launched from the launcher's **Precompile Shaders** button using `acfa_pso_catalog.xpso`) eliminates shader-compilation stutter across sessions.
- **Cross-Vendor GPU Hardening & Automated Crash Autopsy** — Consistent high-performance dGPU selection across NVIDIA, AMD, and Intel GPUs, low-core-count CPU PSO throttling, and automated SEH + D3D12 DRED forensic crash bundles saved to `config/crashes/` to speed up bug reports.
- **Full Controller Support** — Native gamepad support via SDL3 and `gamecontrollerdb.txt` (plus XInput).

### Standalone Windows Launcher (`acfa_launcher.exe`)
- **Direct ISO Mounting & Optional Extraction** — Launch directly from Redump XGD2/XGD3 `.iso` or trimmed `.xiso` disc images, or an extracted folder containing `default.xex`. Includes optional one-click ISO extraction powered by bundled `rexglue.exe` (`rexglue vfs dump`).
- **Auto-Updater, Revert Build Picker & Bug Reporting** — Checks GitHub Releases on startup with an in-app updater, a **Revert Build** button to browse and roll back to any prior GitHub release (download, install, and relaunch) if you ever encounter an issue, and a **Report a Bug** shortcut.
- **One-Click Precompile & Neural PBR Pre-Baker** — Run **Precompile Shaders** or **Bake PBR** (offline DirectML pre-baking of neural normal/specular maps) directly from the launcher, plus an opt-in **Neural Normal & Spec Maps** checkbox (off by default).
- **Centralized Save Management** — Saves are stored in `%APPDATA%\ACFA-Recomp\user` so updates never overwrite progress, with automatic migration from older builds and a manual **Import Save** tool.
- **Hardware-Aware Configuration** — Automatic GPU vendor, DXR 1.1 capability & VRAM probe (for smart SSAA Auto sizing, ray tracing gating, and per-vendor Low Latency gating), persistent `acfa.toml` and `acfa_f6_settings.ini` config, and a procedural tactical HUD backdrop (supports optional custom `launcher_bg.jpg` next to `acfa_launcher.exe`).

### Resolution Scaling, Temporal Upscaling & Anti-Aliasing *(Optional — Live-Switchable via `F6`)*
- **Rational Internal Resolution Scaling** — `720p` (1x Native), `1280x800` (Steam Deck 16:10), `900p` (1.25x), `1080p` (1.5x), `1440p` (2x), and `2160p / 4K` (3x).
- **Multi-Vendor Temporal Upscaling & Native AA** — Zero-recompile live switching in-game across **Performance**, **Balanced**, **Quality**, and **Native Res** modes (automatically disables standard AA while active and restores it when turned off):
  - **NVIDIA DLSS Super Resolution & DLAA** (Streamline SDK `v2.14.16` + NGX) — Selectable presets (`Recommended` auto: `E` DLAA / `K` Qual & Bal / `M` Perf / `L` UltraPerf, plus manual `E` CNN Fast, `J`/`K`/`L`/`M`), with automatic fallback to RUBICON-SR on non-RTX GPUs.
  - **AMD FidelityFX Super Resolution — FSR 4 + Automatic FSR 3.1 Fallback** (FidelityFX SDK `v2.4.0`) — Hardware ML **FSR 4** on RDNA 4 GPUs, automatic **FSR 3.1** fallback on all other DX12 GPUs (including non-AMD cards), **FSR Native AA**, and optional built-in RCAS sharpening.
  - **Intel XeSS Super Resolution & Native AA** (XeSS SDK `v3.0.2`) — Native **XMX** acceleration on Intel Arc GPUs plus cross-vendor **DP4a (SM 6.4)** support on NVIDIA and AMD GPUs.
  - **RUBICON-SR / RUBICON-AA** — Hardware-agnostic D3D12 temporal upscaler and native AA with per-pixel dynamic object motion vectors and Pre-HUD separation.
- **Standard Anti-Aliasing & Supersampling**:
  - Pre-HUD **SMAA 1x** (iryoku v2.8) with seam-safe depth predication and Low/Medium/High/Ultra presets.
  - **SSAA** (`1.25x`, `1.5x`, `2.0x`, and `Auto` with in-game GPU headroom calibration) using linear-space **Lanczos2**, **Mitchell-Netravali bicubic**, or **Box/Area** downsampling filters.
  - **Original (2x MSAA)** and **FXAA** modes.

### Hardware Low Latency *(Optional — Live-Switchable via `F6`)*
- **NVIDIA Reflex** — `On` and `On + Boost` modes with PCL latency telemetry (including NVAPI fallback for GTX GPUs).
- **AMD Radeon Anti-Lag 2** — Dynamically hooks `amdxc64.dll` on RDNA 1+ GPUs (Adrenalin 24.7.1+) with Radeon Latency Monitor (`Alt+Shift+L`) support.
- **Intel XeLL** — Low-latency pacing and frame-stage telemetry for Intel Arc / compatible Xe GPUs.
- **Per-Vendor Gating & Frame Limiter** — Unsupported low-latency options are automatically grayed out in both the launcher and `F6` overlay based on your GPU vendor, paired with a shared low-latency frame-rate limiter (`30–240 FPS` or Unlimited).

### Hardware Ray Tracing Suite *(Optional — DXR 1.1 Inline, Live-Toggleable via `F6`)*
- **DXR 1.1 RT Shadows** — Hardware ray-traced sun shadows across static world geometry and dynamic actors (NEXTs, MTs, turrets) with spatiotemporal denoising, sun-disk soft penumbras, and optional Guest CSM bypass for major GPU savings.
- **DXR 1.1 RTAO** — Dual-band (near mech + macro architectural) ray-traced ambient occlusion with temporal denoising, 2/4/8 sample modes, and full/half-res options.
- **DXR 1.1 RT Reflections (RTR)** — Hardware ray-traced GGX specular reflections with octahedral environment fallback and spatiotemporal denoising.
- **DXR 1.1 RTGI** — Screen-probe L1-SH hardware ray-traced global illumination (replace native ambient or additive bounce) with multi-tier sky/albedo evaluation.

### Upgraded Raster Lighting, Shadows, Reflections & Detail *(Optional — Live-Toggleable via `F6`)*
- **Upgraded Shadows (CSM & VSM Clipmaps)** — Choose between **Virtual Shadow Maps (VSM)** (raster shadow clipmaps with static page caching and Vogel disk PCF) or upgraded **CSM** (2x `3840x3840` cascade resolution, full 4-cascade receiver forcing, **All-FLVER Map & Object Shadow Synthesis** for single-sided `SMD4` shadow casting, 5x5 Tent PCF, opt-in **NVIDIA PCSS**, and screen-space **Contact Shadows**).
- **Visibility-Bitmask GTAO & Raster Global Illumination (`RUBICON-GI`)** — Half-res or full-res Bitmask GTAO and world-space hash-grid + sweep `RUBICON-GI` for non-RT setups.
- **Stochastic Hi-Z SSR & Upgraded Planar Water Reflections** — Raster stochastic GGX screen-space reflections plus half-render-resolution planar water reflections (reflecting all MapPieces, buildings, objects, and enemies).
- **Forward+ 96-Light Tiled Lighting & In-Game Pointlight Editor** — Tiled dynamic point lights with per-map persistence (`config/pointlights/`), live editor, and launcher toggle.
- **Physically-Based GGX BRDF** — Direct GGX specular, Lagarde Fresnel, Karis EnvBRDF cubemap reflections, and Hammon rough diffuse (live-toggleable back to the original Xbox 360 Phong shading).
- **Hardware Landscape Tessellation** — Outward-only Phong curvature smoothing and world/texture micro-relief displacement for terrain with shadow-caster alignment.
- **Neural Normal & Specular Maps (Optional, Off by Default)** — Fills in surfaces that originally lacked normal or specular maps using bundled ONNX Runtime + DirectML models (`DeepBump` + `1x-PBRify`) with BC5/BC3 disk caching and offline launcher pre-baking (**Bake PBR**).
- **Material Studio & Per-Mission Visual Presets** — Live per-texture roughness, metallic, normal, and reflection overrides (`config/acfa_materials.ini`) and per-map/mission presets (`config/presets/`).
- **Smooth SFX Bicubic Upsampling, Volumetric Fog (Optional) & LOD Pop-In Disable** — High-res bicubic SFX upsampling, optional `160x90x64` 3D froxel volumetric shafts, live toggles to disable Xbox 360 mesh/texture/shadow LOD pop-in, and up to **16x Anisotropic Filtering**.

### Post-Processing, Image Controls & In-Game `F6` Overlay
- **Upgraded Bloom, Depth of Field & Auto Exposure** — Choose between Vanilla, **OG+ Bloom** (high-res faithful multi-octave) / Upgraded HDR Bloom, **OG+ DoF** (2-pass depth-aware bilateral Gaussian) / Upgraded Bokeh DoF, and **GGX Histogram Auto Exposure**.
- **Post-Processing Toggles** — Independently disable **Motion Blur** (`CameraBlur`, boost `ZoomBlur`, `Sfx_Blur`), **Depth of Field** (and mirage), and **Film Grain** (with automatic exposure compensation so image brightness stays faithful).
- **Image Grading & Sharpening** — Live exposure, gamma, contrast, saturation, lift/gain controls, and **Detail-Adaptive / AMD CAS Sharpening** (with live A/B split-screen comparison).
- **Simple / Dev `F6` Modes, GPU Profiler & Debug Suite** — Clean **Simple Mode** for everyday tweaking or **Dev Mode** with a live per-pass D3D12 GPU timestamp profiler (Game Engine vs. Visual Effects breakdown), toggleable mini performance HUD, and 35+ diagnostic debug views.

---

## System Requirements (Release Users)

- **OS:** Windows 10 or Windows 11 (64-bit)
- **GPU:** DirectX 12 capable GPU (recommended) or Vulkan 1.2+ GPU
- **Runtime:** [Microsoft Visual C++ 2015–2022 Redistributable (x64)](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist)
- **Game Data:** Your own legally obtained Xbox 360 copy of *Armored Core: For Answer* (`.iso`, `.xiso`, or extracted folder containing `default.xex`).
  - **Supported Regions:** USA (NTSC-U / PAL matching XEX) is the primary supported release. **Initial support for the Japanese ROM** is now included via multi-variant auto-detection, though there could still be issues that I will need to investigate through your `acfa_*.log` files (found in the `logs/` folder) when reported.

---

## Quick Start (Pre-built Release)

1. Download the latest `ACFA-Recomp-v*-win-x64.zip` from the [Releases](https://github.com/fromsoftserve/ACFA-Recomp/releases) page and extract it to a folder.
2. Run **`acfa_launcher.exe`**.
3. Click **Browse ISO / XISO...** to select your `.iso` / `.xiso` disc image (or **Browse Folder...** for an already-extracted folder containing `default.xex`).
   - *Direct ISO Mount works out of the box.* You can optionally click **Extract ISO...** to dump files using the bundled `rexglue.exe`.
4. Choose your preferred resolution, upscaling / anti-aliasing, low latency, and graphics options.
5. Click **PLAY**.
6. Press **`F6`** in-game at any time to open the live graphics, profiler & debug overlay.

---

## Building from Source

### Prerequisites
- Windows 10/11 x64
- Visual Studio 2022 (or Build Tools) with **Desktop development with C++** and Windows 10/11 SDK
- **LLVM / Clang 22** (on `PATH` or staged in `tools/llvm-22/bin`)
- CMake 3.25+ and Ninja (bundled with Visual Studio 2022)
- Python 3.x

### Setup & Build
1. Clone this repository:
   ```powershell
   git clone https://github.com/fromsoftserve/ACFA-Recomp.git
   cd ACFA-Recomp
   ```
2. Clone ReXGlue SDK at tag `v0.15.0` and apply the cumulative AC:FA patch:
   ```powershell
   git clone https://github.com/rexglue/rexglue-sdk.git thirdparty/rexglue-sdk
   git -C thirdparty/rexglue-sdk checkout v0.15.0
   git -C thirdparty/rexglue-sdk apply "patches/rexglue-sdk-v0.15.0-acfa.patch"
   ```
3. Place your legally obtained extracted USA game files (including `default.xex`) into `assets/`, and your legally obtained Japanese `default.xex` into `assets/jp/` (both variants are compiled into `acfa.exe`).
4. Run codegen, configure, and build `acfa.exe` (Release):
   ```powershell
   .\scripts\build.ps1 -Action all -Config Release
   ```
5. Build the standalone Giga Launcher from [`FSS-Armored-Core-Gigalauncher/AC-Launcher`](https://github.com/FSS-Armored-Core-Gigalauncher/AC-Launcher) (sibling checkout `D:\AC-Recomp\ac-launcher`):
   ```powershell
   & "D:\AC-Recomp\ac-launcher\build.ps1" -Config Release
   ```
6. Package a clean distributable zip + `manifest.json` into `dist/` (uses the version in `VERSION.txt`, or pass `-Version "X.Y.Z"`):
   ```powershell
   .\scripts\package_release.ps1
   ```

> **ReXGlue Configuration Docs:** See [`AC-Launcher/CONFIG_SCHEMA.md`](https://github.com/FSS-Armored-Core-Gigalauncher/AC-Launcher/blob/main/CONFIG_SCHEMA.md) for the exact `acfa.toml` and `acfa_f6_settings.ini` keys managed by the launcher.

---

## Frequently Asked Questions (FAQ)

### Are you planning on making any gameplay changes?
No gameplay changes will be made at all. If you heard from someone that I am thinking of making those changes or have made those changes, that is a lie. That's why this project is open source, so you can check the code yourself and see that no, I'm not making any gameplay changes at all.

### Is this one of those "native ports" that is actually just an emulator shoved into a container and then essentially specialized for that game?
No. This is purely based on the Recomp framework (ReXGlue), and that's it.

### Is this related to or a fork of the Armored Core Re-Answered Recomp project?
No. This project was started with just the Recomp framework (ReXGlue), fresh, and that's it.

---

## Development & AI-Assisted Workflow

This project was built collaboratively between a human lead and **Google's Gemini Neon model**, combining FromSoftware-specific reverse-engineering experience with AI-assisted C++ and shader implementation:

- **Direction, Domain Knowledge & Debugging (Human):** Project architecture, visual direction, and day-to-day debugging are driven by hands-on experience with FromSoftware's engines—knowing how their files are structured, how their Xbox 360-era rendering pipelines handle passes, lighting, shadows, and post-processing, and recognizing what looks right or wrong in-game. Every feature is guided, tested live, profiled, and verified manually, with specific technical feedback and visual/frame-level diagnostics steering each fix.
- **Implementation & Rapid Iteration (Google's Gemini Neon):** The model handles the bulk of the raw code writing—translating specifications and debugging findings into C++, HLSL shaders, ReXGlue SDK patches, D3D12 render hooks, ImGui debug tooling, and launcher/build scripts—allowing complex rendering features and fixes to be prototyped, tested, and refined much faster than writing everything by hand.

In short, nothing here is blind "one-shot" generation: human engine knowledge sets the target and catches edge cases, while the model accelerates the low-level coding required to get there.

---

## Credits & Licensing

- **ACFA-Recomp** (this repository): **BSD 3-Clause License** — see [LICENSE](LICENSE).
- **ReXGlue SDK v0.15.0** — Tom Clay (BSD 3-Clause)
- **Xenia Project** — Ben Vanik & contributors (BSD 3-Clause)
- **`rexglue.exe` CLI Tool** — GPL-2.0-or-later (due to GNU binutils `ppc-dis.c`); corresponding source links are in [licenses/rexglue/rexglue-NOTICE.txt](licenses/rexglue/rexglue-NOTICE.txt).
- **Third-Party Components** (NVIDIA Streamline / DLSS / Reflex, AMD FidelityFX FSR / Anti-Lag 2, Intel XeSS / XeLL, FFmpeg LGPL-2.1+, libmspack LGPL-2.1+, SDL3 zlib, SMAA MIT, Dear ImGui MIT, etc.): see [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md) and the [licenses/](licenses/) directory.
