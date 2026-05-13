# openvr-pitch-driver installer.
# Right-click install.cmd → "Run as administrator" — OR — just double-click; UAC will prompt.
#
# What this does:
#   1. Runs the upstream OVRMC v3.6.0 installer (registers the SteamVR driver scaffolding)
#   2. Backs up the upstream OVRMC driver DLL with a .upstream-bak suffix
#   3. Drops our patched DLL on top
#
# Reversible via uninstall.cmd.

$ErrorActionPreference = 'Stop'

# Self-elevate via UAC if not already running as administrator.
if (-not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
        ).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Write-Host "Requesting administrator privileges..."
    $args = "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`""
    Start-Process powershell -Verb RunAs -ArgumentList $args
    exit
}

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$drvDir = "C:\Program Files (x86)\Steam\steamapps\common\SteamVR\drivers\00vrmotioncompensation\bin\win64"
$ovrmcInstaller = Join-Path $here "OpenVR-MotionCompensation_0_3_6.exe"
$patchedDll = Join-Path $here "driver_00vrmotioncompensation.dll"

function Pause-ForExit {
    Write-Host ""
    Read-Host "Press Enter to close"
}

# --- Sanity checks ---

if (-not (Test-Path "C:\Program Files (x86)\Steam\steamapps\common\SteamVR")) {
    Write-Host "ERROR: SteamVR not found at the standard location." -ForegroundColor Red
    Write-Host "Install SteamVR from Steam first, then re-run this installer."
    Pause-ForExit; exit 1
}

if (-not (Test-Path $ovrmcInstaller)) {
    Write-Host "ERROR: $ovrmcInstaller not found." -ForegroundColor Red
    Write-Host "Make sure you extracted the entire release zip into one folder."
    Pause-ForExit; exit 1
}

if (-not (Test-Path $patchedDll)) {
    Write-Host "ERROR: $patchedDll not found." -ForegroundColor Red
    Write-Host "Make sure you extracted the entire release zip into one folder."
    Pause-ForExit; exit 1
}

# --- Warn if SteamVR/Steam are running ---

$running = Get-Process | Where-Object {
    @("vrserver","vrmonitor","steam","steamwebhelper") -contains $_.Name
}
if ($running) {
    Write-Host "WARNING: the following are running and may interfere with install:" -ForegroundColor Yellow
    $running | ForEach-Object { Write-Host "  $($_.Name) (PID $($_.Id))" }
    Write-Host ""
    $resp = Read-Host "Close them automatically and continue? [y/N]"
    if ($resp -ne 'y' -and $resp -ne 'Y') {
        Write-Host "Aborted. Close Steam + SteamVR manually then re-run."
        Pause-ForExit; exit 1
    }
    $running | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Seconds 3
}

# --- Run OVRMC installer ---

Write-Host ""
Write-Host "[1/2] Installing OVRMC scaffolding (silent)..." -ForegroundColor Cyan
$proc = Start-Process -FilePath $ovrmcInstaller -ArgumentList "/S" -Wait -PassThru
if ($proc.ExitCode -ne 0) {
    Write-Host "OVRMC installer returned exit code $($proc.ExitCode)." -ForegroundColor Red
    Write-Host "Driver may not be registered with SteamVR. Aborting before DLL swap."
    Pause-ForExit; exit 1
}
Start-Sleep -Seconds 2

if (-not (Test-Path $drvDir)) {
    Write-Host "ERROR: $drvDir was not created by the OVRMC installer." -ForegroundColor Red
    Write-Host "Driver registration appears to have failed."
    Pause-ForExit; exit 1
}

# --- Swap DLL ---

Write-Host "[2/2] Installing patched driver DLL..." -ForegroundColor Cyan
$cur = Join-Path $drvDir "driver_00vrmotioncompensation.dll"
$bak = "$cur.upstream-bak"

if (-not (Test-Path $bak)) {
    Copy-Item $cur $bak
    Write-Host "  Backed up upstream DLL: $bak"
}
Copy-Item $patchedDll $cur -Force
Write-Host "  Installed: $cur"

Write-Host ""
Write-Host "Done." -ForegroundColor Green
Write-Host ""
Write-Host "Next steps:"
Write-Host "  1. Launch SteamVR (will auto-launch when you put the headset on)"
Write-Host "  2. Default rotation: -90 deg (full supine — looking straight up)"
Write-Host "  3. Adjust live with F6-F11:"
Write-Host "       F6 = -5 deg     F7 = +5 deg     F8 = -1 deg (fine)"
Write-Host "       F9 = +1 deg     F10 = reset     F11 = toggle on/off"
Write-Host "  4. Your preferred angle is saved to C:\Users\Public\ovrmc-static-pitch.txt"
Write-Host "     and restored across SteamVR restarts."
Pause-ForExit
