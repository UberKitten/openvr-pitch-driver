# openvr-pitch-driver uninstaller.
# Restores the upstream OVRMC driver DLL. Does NOT remove OVRMC itself —
# you can keep that or remove it via Settings → Apps.

$ErrorActionPreference = 'Stop'

if (-not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
        ).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Write-Host "Requesting administrator privileges..."
    $args = "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`""
    Start-Process powershell -Verb RunAs -ArgumentList $args
    exit
}

$drvDir = "C:\Program Files (x86)\Steam\steamapps\common\SteamVR\drivers\00vrmotioncompensation\bin\win64"
$cur = Join-Path $drvDir "driver_00vrmotioncompensation.dll"
$bak = "$cur.upstream-bak"

function Pause-ForExit {
    Write-Host ""
    Read-Host "Press Enter to close"
}

if (-not (Test-Path $bak)) {
    Write-Host "No backup found at $bak." -ForegroundColor Yellow
    Write-Host "The pitch-driver may not be installed, or it was installed manually."
    Write-Host "To fully remove OVRMC, use Settings -> Apps -> OpenVR-MotionCompensation."
    Pause-ForExit; exit 0
}

# Warn if SteamVR/Steam running
$running = Get-Process | Where-Object {
    @("vrserver","vrmonitor","steam","steamwebhelper") -contains $_.Name
}
if ($running) {
    Write-Host "WARNING: the following are running and hold the driver DLL:" -ForegroundColor Yellow
    $running | ForEach-Object { Write-Host "  $($_.Name) (PID $($_.Id))" }
    $resp = Read-Host "Close them automatically? [y/N]"
    if ($resp -eq 'y' -or $resp -eq 'Y') {
        $running | Stop-Process -Force -ErrorAction SilentlyContinue
        Start-Sleep -Seconds 3
    }
}

Write-Host "Restoring upstream DLL..."
Copy-Item $bak $cur -Force
Remove-Item $bak -Force
Write-Host "Done. Original OVRMC driver restored." -ForegroundColor Green
Write-Host ""
Write-Host "The persisted pitch file (C:\Users\Public\ovrmc-static-pitch.txt) was left in place."
Write-Host "Delete it manually if you want a clean removal."
Pause-ForExit
