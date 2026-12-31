param(
    [ValidateSet("Debug", "RelWithDebInfo", "Release")]
    [string]$Config = "RelWithDebInfo",

    [string]$RexSdkDir = "",
    [switch]$NoWatch,
    [switch]$NoLiveReload,
    [switch]$Detached,
    [int]$WaitForIpcSeconds = 25,
    [string[]]$ExtraArgs = @()
)

$ErrorActionPreference = "Stop"

$GameTag = "acfa"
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

function Wait-ForWorkbenchIpc {
    param([int]$GamePid, [int]$TimeoutSec)
    if ($TimeoutSec -le 0) { return $false }
    $pythonCmd = Get-Command python -ErrorAction SilentlyContinue
    if (-not $pythonCmd -or -not (Test-Path (Join-Path $WorkbenchServer "ipc_client.py"))) {
        return $false
    }
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    $env:PYTHONPATH = $WorkbenchServer
    while ((Get-Date) -lt $deadline) {
        $alive = Get-Process -Id $GamePid -ErrorAction SilentlyContinue
        if (-not $alive) {
            Write-Warning "[dev_launch] Game process PID $GamePid exited before IPC pipe came up!"
            return $false
        }
        $pingOut = & $pythonCmd.Source -c "import ipc_client
try:
    r = ipc_client.send_request('$GameTag', {'cmd':'ping'}, timeout_ms=800)
    print('OK' if r.get('ok') else 'NO')
except Exception:
    print('NO')" 2>$null
        if ($pingOut -match "OK") {
            return $true
        }
        Start-Sleep -Milliseconds 400
    }
    return $false
}

function Write-LaunchReceipt {
    param([int]$GamePid, [int]$WatcherPid, [bool]$IpcReady)
    $cfgDir = Join-Path $RepoRoot "config"
    if (-not (Test-Path $cfgDir)) { New-Item -ItemType Directory -Path $cfgDir -Force | Out-Null }
    $exeInfo = Get-Item $ExePath
    $receipt = [ordered]@{
        game = $GameTag
        config = $Config
        game_pid = $GamePid
        watcher_pid = $WatcherPid
        cinder_watch_enabled = ($WatcherPid -gt 0)
        ipc_ready = $IpcReady
        exe_path = $ExePath
        exe_mtime_utc = $exeInfo.LastWriteTimeUtc.ToString("o")
        launched_at_utc = (Get-Date).ToUniversalTime().ToString("o")
    }
    $receipt | ConvertTo-Json -Depth 4 | Set-Content -Path (Join-Path $cfgDir "last_launch.json") -Encoding UTF8
}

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
                $watchArgs += @("--reload-game", $GameTag)
            }
            Write-Host "[dev_launch] Starting Cinder live watcher ($CinderDir -> live_reload=$(-not $NoLiveReload))"
            $watcherProc = Start-Process -FilePath $pythonCmd.Source -ArgumentList $watchArgs -WorkingDirectory $RepoRoot -WindowStyle Hidden -PassThru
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
    $gameProc = Start-Process -FilePath $ExePath -ArgumentList $gameArgs -WorkingDirectory $RunDir -PassThru
    $watcherPid = if ($watcherProc) { $watcherProc.Id } else { 0 }

    $ipcReady = Wait-ForWorkbenchIpc -GamePid $gameProc.Id -TimeoutSec $WaitForIpcSeconds
    Write-LaunchReceipt -GamePid $gameProc.Id -WatcherPid $watcherPid -IpcReady $ipcReady
    if ($ipcReady) {
        Write-Host "[dev_launch] IPC READY (\\.\pipe\fss_gpu_ipc_$GameTag, game PID $($gameProc.Id), watcher PID $watcherPid)"
    } else {
        Write-Warning "[dev_launch] IPC pipe not yet ready after ${WaitForIpcSeconds}s (game PID $($gameProc.Id))."
    }

    if ($Detached) {
        if ($watcherPid -gt 0) {
            $reaperScript = "Wait-Process -Id $($gameProc.Id) -ErrorAction SilentlyContinue; Stop-Process -Id $watcherPid -Force -ErrorAction SilentlyContinue"
            Start-Process -FilePath "powershell.exe" -ArgumentList @("-NoProfile", "-WindowStyle", "Hidden", "-Command", $reaperScript) -WindowStyle Hidden | Out-Null
        }
        $watcherProc = $null
        exit 0
    }

    $gameProc.WaitForExit()
    exit $gameProc.ExitCode
}
finally {
    if ($watcherProc -and -not $watcherProc.HasExited) {
        Write-Host "[dev_launch] Stopping Cinder live watcher (PID $($watcherProc.Id))"
        Stop-Process -Id $watcherProc.Id -Force -ErrorAction SilentlyContinue
    }
}
