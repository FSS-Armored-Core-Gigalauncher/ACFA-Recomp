param(
    [ValidateSet("Debug", "RelWithDebInfo", "Release")]
    [string]$Config = "RelWithDebInfo",

    [switch]$NoWatch,
    [switch]$NoLiveReload,
    [string[]]$ExtraArgs = @()
)

$ErrorActionPreference = "Stop"

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$RunDir = Join-Path $RepoRoot "out\build\win-amd64\$Config"
$ExePath = Join-Path $RunDir "acfa.exe"
$ConfigFile = Join-Path $RunDir "acfa.toml"
$AssetsDir = Join-Path $RepoRoot "assets"

if (-not (Test-Path $ExePath)) {
    throw "acfa.exe not found at $ExePath (build $Config first with scripts\build.ps1)"
}

$WorkbenchServer = if ($env:FSS_GPU_WORKBENCH_SERVER) {
    $env:FSS_GPU_WORKBENCH_SERVER
} else {
    Join-Path $env:USERPROFILE ".gemini\config\plugins\fss-gpu-workbench\server"
}
$CinderDir = Join-Path $RepoRoot "shaders\cinder"
$GenCppDir = Join-Path $RepoRoot "thirdparty\rexglue-sdk\src\gpu\xenos\d3d12\generated"
$ShaderIncludeDir = Join-Path $RepoRoot "thirdparty\rexglue-sdk\src\gpu\xenos\shaders"
$Bytecode51Dir = Join-Path $ShaderIncludeDir "bytecode\d3d12_5_1"

$watcherProc = $null
try {
    if (-not $NoWatch -and (Test-Path (Join-Path $WorkbenchServer "cinder\cli.py")) -and (Test-Path $CinderDir)) {
        $pythonCmd = Get-Command python -ErrorAction SilentlyContinue
        if ($pythonCmd) {
            $env:PYTHONPATH = $WorkbenchServer
            $watchArgs = @(
                "-m", "cinder.cli", "watch", "`"$CinderDir`"",
                "-o", "`"$GenCppDir`"",
                "-b", "`"$Bytecode51Dir`"",
                "-I", "`"$ShaderIncludeDir`"",
                "--strict"
            )
            if (-not $NoLiveReload) {
                $watchArgs += @("--reload-game", "acfa")
            }
            Write-Host "[dev_launch] Starting Cinder live watcher ($CinderDir -> live_reload=$(-not $NoLiveReload))"
            $watcherProc = Start-Process -FilePath $pythonCmd.Source -ArgumentList $watchArgs -WorkingDirectory $RepoRoot -NoNewWindow -PassThru
        } else {
            Write-Warning "[dev_launch] python not found on PATH; launching acfa.exe without Cinder watcher."
        }
    }

    $gameArgs = @(
        "--config_file=`"$ConfigFile`"",
        "--game_data_root=`"$AssetsDir`""
    )
    if ($ExtraArgs.Count -gt 0) {
        $gameArgs += $ExtraArgs
    }

    Write-Host "[dev_launch] Launching $ExePath ($Config)"
    $gameProc = Start-Process -FilePath $ExePath -ArgumentList $gameArgs -WorkingDirectory $RunDir -Wait -PassThru
    exit $gameProc.ExitCode
}
finally {
    if ($watcherProc -and -not $watcherProc.HasExited) {
        Write-Host "[dev_launch] Stopping Cinder live watcher (PID $($watcherProc.Id))"
        Stop-Process -Id $watcherProc.Id -Force -ErrorAction SilentlyContinue
    }
}
