param(
    [string]$Cartridge = "",
    [string]$RexSdkDir = "",
    [switch]$LiveReload,
    [switch]$CheckOnly,
    [switch]$Watch,
    [switch]$Quiet,
    [switch]$ForceVerify
)

$ErrorActionPreference = "Stop"

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$WorkbenchServer = if ($env:FSS_GPU_WORKBENCH_SERVER) {
    $env:FSS_GPU_WORKBENCH_SERVER
} else {
    Join-Path $env:USERPROFILE ".gemini\config\plugins\fss-gpu-workbench\server"
}
$ResolvedSdkRoot = $null
if (-not [string]::IsNullOrWhiteSpace($RexSdkDir)) {
    $ResolvedSdkRoot = (Resolve-Path $RexSdkDir).Path
} else {
    $SdkCandidates = @(
        "D:\AC-Recomp\rexglue-sdk",
        (Join-Path (Split-Path -Parent $RepoRoot) "rexglue-sdk"),
        (Join-Path $RepoRoot "thirdparty\rexglue-sdk")
    )
    foreach ($cand in $SdkCandidates) {
        if (Test-Path (Join-Path $cand "CMakeLists.txt")) {
            $ResolvedSdkRoot = (Resolve-Path $cand).Path
            break
        }
    }
    if (-not $ResolvedSdkRoot) {
        $ResolvedSdkRoot = Join-Path $RepoRoot "thirdparty\rexglue-sdk"
    }
}
$CinderDir = Join-Path $RepoRoot "shaders\cinder"
$GenCppDir = Join-Path $ResolvedSdkRoot "src\gpu\xenos\d3d12\generated"
$ShaderIncludeDir = Join-Path $ResolvedSdkRoot "src\gpu\xenos\shaders"
$Bytecode51Dir = Join-Path $ShaderIncludeDir "bytecode\d3d12_5_1"

if (-not (Test-Path (Join-Path $WorkbenchServer "cinder\cli.py"))) {
    if (-not $Quiet) {
        Write-Host "[Cinder] Compiler not installed at $WorkbenchServer; using checked-in generated shaders/headers."
    }
    exit 0
}

$env:PYTHONPATH = $WorkbenchServer

if ($Watch) {
    $watchTarget = if ($Cartridge) { $Cartridge } else { $CinderDir }
    $cliArgs = @(
        "-m", "cinder.cli", "watch", $watchTarget,
        "-o", $GenCppDir,
        "-b", $Bytecode51Dir,
        "-I", $ShaderIncludeDir,
        "--strict"
    )
    if ($LiveReload) {
        $cliArgs += @("--reload-game", "acfa")
    }
    python @cliArgs
    exit $LASTEXITCODE
}

$BuildTarget = if ($Cartridge) { $Cartridge } else { $CinderDir }

if ($CheckOnly) {
    $Files = if ($Cartridge) { @(Get-Item $Cartridge) } else { Get-ChildItem -Path $CinderDir -Filter "*.cnd" | Sort-Object Name }
    foreach ($f in $Files) {
        if (-not $Quiet) { Write-Host "[Cinder] $($f.Name)" }
        python -m cinder.cli check $f.FullName --strict
        if ($LASTEXITCODE -ne 0) { throw "Cinder check failed on $($f.Name)" }
    }
} else {
    $cliArgs = @(
        "-m", "cinder.cli", "build", $BuildTarget,
        "-o", $GenCppDir,
        "-b", $Bytecode51Dir,
        "-I", $ShaderIncludeDir,
        "--verify-shaders",
        "--strict"
    )
    if ($ForceVerify) { $cliArgs += "--force-verify" }
    if ($Quiet)       { $cliArgs += "--quiet" }
    if ($LiveReload)  { $cliArgs += @("--reload-game", "acfa") }
    python @cliArgs
    if ($LASTEXITCODE -ne 0) {
        throw "Cinder build failed on $BuildTarget"
    }
}

if (-not $Quiet) { Write-Host "Cinder compilation complete." }
