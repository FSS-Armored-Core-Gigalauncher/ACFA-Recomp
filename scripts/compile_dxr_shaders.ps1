param(
    [string]$DxcPath = ""
)

$ErrorActionPreference = "Stop"

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$ShaderDir = Join-Path $RepoRoot "thirdparty\rexglue-sdk\src\gpu\xenos\shaders"
$Out65Dir = Join-Path $ShaderDir "bytecode\d3d12_6_5"
$Out51Dir = Join-Path $ShaderDir "bytecode\d3d12_5_1"

if ([string]::IsNullOrWhiteSpace($DxcPath)) {
    $cmd = Get-Command dxc.exe -ErrorAction SilentlyContinue
    if ($cmd) {
        $DxcPath = $cmd.Source
    } else {
        $candidates = @(
            "C:\VulkanSDK\1.4.363.0\Bin\dxc.exe",
            "C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\dxc.exe",
            "C:\Program Files (x86)\Windows Kits\10\bin\10.0.22621.0\x64\dxc.exe"
        )
        $DxcPath = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
    }
}
if (-not $DxcPath -or -not (Test-Path $DxcPath)) {
    throw "dxc.exe not found. Pass -DxcPath or install Vulkan SDK / Windows SDK."
}

$FxcCandidates = Get-ChildItem "C:\Program Files (x86)\Windows Kits\10\bin\*\x64\fxc.exe" -ErrorAction SilentlyContinue |
    Sort-Object FullName -Descending
$FxcPath = if ($FxcCandidates) { $FxcCandidates[0].FullName } else { "" }

New-Item -ItemType Directory -Force -Path $Out65Dir | Out-Null
New-Item -ItemType Directory -Force -Path $Out51Dir | Out-Null

$DxrShaders = @(
    @{ Src = "acfa_rt_shadow_trace.cs.hlsl"; Out = "acfa_rt_shadow_trace_cs.h"; Sym = "acfa_rt_shadow_trace_cs" },
    @{ Src = "acfa_froxel_inject_rt.cs.hlsl"; Out = "acfa_froxel_inject_rt_cs.h"; Sym = "acfa_froxel_inject_rt_cs" },
    @{ Src = "acfa_gi_rt_seed.cs.hlsl"; Out = "acfa_gi_rt_seed_cs.h"; Sym = "acfa_gi_rt_seed_cs" }
)

foreach ($s in $DxrShaders) {
    $srcPath = Join-Path $ShaderDir $s.Src
    if (-not (Test-Path $srcPath)) {
        Write-Host "[SKIP] $($s.Src) (not created yet)"
        continue
    }
    $outPath = Join-Path $Out65Dir $s.Out
    Write-Host "[DXC cs_6_5] $($s.Src) -> $($s.Out)"
    & $DxcPath -T cs_6_5 -E main -O3 -WX -I $ShaderDir -Vn $s.Sym -Fh $outPath $srcPath
    if ($LASTEXITCODE -ne 0) {
        throw "DXC failed compiling $($s.Src)"
    }
}

$Sm51Shaders = @(
    @{ Src = "acfa_rt_shadow_denoise.cs.hlsl"; Out = "acfa_rt_shadow_denoise_cs.h"; Sym = "acfa_rt_shadow_denoise_cs" },
    @{ Src = "acfa_mesh_skin.cs.hlsl"; Out = "acfa_mesh_skin_cs.h"; Sym = "acfa_mesh_skin_cs" },
    @{ Src = "acfa_shadow_mask.cs.hlsl"; Out = "acfa_shadow_mask_cs.h"; Sym = "kAcfaShadowMaskCS" },
    @{ Src = "acfa_debug_view.cs.hlsl"; Out = "acfa_debug_view_cs.h"; Sym = "kAcfaDebugViewCS" }
)

foreach ($s in $Sm51Shaders) {
    $srcPath = Join-Path $ShaderDir $s.Src
    if (-not (Test-Path $srcPath)) {
        Write-Host "[SKIP] $($s.Src) (not created yet)"
        continue
    }
    if (-not $FxcPath) {
        throw "fxc.exe not found for SM 5.1 shader $($s.Src)"
    }
    $outPath = Join-Path $Out51Dir $s.Out
    Write-Host "[FXC cs_5_1] $($s.Src) -> $($s.Out)"
    & $FxcPath /T cs_5_1 /E main /O3 /WX /I $ShaderDir /Vn $s.Sym /Fh $outPath $srcPath
    if ($LASTEXITCODE -ne 0) {
        throw "FXC failed compiling $($s.Src)"
    }
}

Write-Host "Shader compilation complete."
