# Dev iteration: rebuild driver DLL, hot-swap into SteamVR drivers dir, restart SteamVR.
# Use this for every iteration where you change STATIC_PITCH_DEG_DEFAULT or other driver code.
# Run from anywhere — script locates the repo via $PSScriptRoot.

$repo = Split-Path -Parent $PSScriptRoot
$msbuild = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\MSBuild.exe"
$src = "$repo\driver_vrmotioncompensation\bin\x64\driver_00vrmotioncompensation.dll"
$drvDir = "C:\Program Files (x86)\Steam\steamapps\common\SteamVR\drivers\00vrmotioncompensation\bin\win64"
$cur = "$drvDir\driver_00vrmotioncompensation.dll"
$names = @("vrserver","vrmonitor","vrcompositor","vrdashboard","vrwebhelper","vrstartup",
           "OpenVR-MotionCompensationOverlay","steamvr_app","steamvr_room_setup","SteamVR",
           "steamtours","fpsVR","OVR Toolkit Settings")

Write-Host "[1/4] Building..."
& $msbuild "$repo\driver_vrmotioncompensation\driver_vrmotioncompensation.vcxproj" `
    /p:Configuration=Release /p:Platform=x64 /p:SolutionDir="$repo\" /m /v:minimal /nologo
if ($LASTEXITCODE -ne 0) { Write-Error "Build failed"; exit 1 }

Write-Host "[2/4] Stopping SteamVR..."
Get-Process | Where-Object { $names -contains $_.Name } | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Seconds 3
$still = Get-Process | Where-Object { $names -contains $_.Name }
if ($still) { Write-Host "  still running, force-killing again..."; $still | Stop-Process -Force; Start-Sleep -Seconds 2 }

Write-Host "[3/4] Swapping DLL..."
try {
    Copy-Item $src $cur -Force -ErrorAction Stop
    Write-Host "  Copied cleanly"
} catch {
    Write-Host "  Direct copy failed, using rename trick"
    $stash = "$cur.locked-$([int](Get-Date -UFormat %s))"
    Move-Item $cur $stash -Force
    Copy-Item $src $cur -Force
}
Get-Item $cur | Select-Object @{N='DLL';E={$_.Length}}, LastWriteTime | Format-Table -AutoSize

Set-Content -Path "$drvDir\driver_motioncompensation.log" -Value "" -Force -ErrorAction SilentlyContinue

Write-Host "[4/4] Starting SteamVR..."
Start-Process "steam://run/250820"
Write-Host "  Launched. Wait ~10 sec then put on the headset."
