# Deep variant: also restarts Steam.exe. Needed when our driver gets loaded into the
# persistent Steam process and can't be cleanly replaced there without killing Steam.
# Use after changes to HmdDriverFactory, isInVrServerProcess, or thread-startup logic
# (see CLAUDE.md "When deep restart is required").

$repo = Split-Path -Parent $PSScriptRoot
$msbuild = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\MSBuild.exe"
$src = "$repo\driver_vrmotioncompensation\bin\x64\driver_00vrmotioncompensation.dll"
$drvDir = "C:\Program Files (x86)\Steam\steamapps\common\SteamVR\drivers\00vrmotioncompensation\bin\win64"
$cur = "$drvDir\driver_00vrmotioncompensation.dll"
$vrNames = @("vrserver","vrmonitor","vrcompositor","vrdashboard","vrwebhelper","vrstartup",
             "OpenVR-MotionCompensationOverlay","steamvr_app","steamvr_room_setup","SteamVR",
             "steamtours","fpsVR","OVR Toolkit Settings","vrwatchdog")
$steamNames = @("steam","steamwebhelper","steamservice")

Write-Host "[1/5] Building..."
& $msbuild "$repo\driver_vrmotioncompensation\driver_vrmotioncompensation.vcxproj" `
    /p:Configuration=Release /p:Platform=x64 /p:SolutionDir="$repo\" /m /v:minimal /nologo
if ($LASTEXITCODE -ne 0) { Write-Error "Build failed"; exit 1 }

Write-Host "[2/5] Stopping SteamVR processes..."
Get-Process | Where-Object { $vrNames -contains $_.Name } | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Seconds 2

Write-Host "[3/5] Stopping Steam (releases DLL hold)..."
Get-Process | Where-Object { $steamNames -contains $_.Name } | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Seconds 3

$still = Get-Process | Where-Object { ($vrNames + $steamNames) -contains $_.Name }
if ($still) { Write-Host "  still alive: $($still.Name -join ', ')"; $still | Stop-Process -Force; Start-Sleep -Seconds 2 }

Write-Host "[4/5] Swapping DLL..."
try {
    Copy-Item $src $cur -Force -ErrorAction Stop
    Write-Host "  Copied cleanly"
} catch {
    Write-Host "  Direct copy failed, using rename trick: $_"
    $stash = "$cur.locked-$([int](Get-Date -UFormat %s))"
    Move-Item $cur $stash -Force
    Copy-Item $src $cur -Force
}
Get-Item $cur | Select-Object @{N='DLL';E={$_.Length}}, LastWriteTime | Format-Table -AutoSize

Set-Content -Path "$drvDir\driver_motioncompensation.log" -Value "" -Force -ErrorAction SilentlyContinue

Write-Host "[5/5] Relaunching Steam (it will auto-load the new DLL)..."
Start-Process "C:\Program Files (x86)\Steam\steam.exe"
Write-Host "  Waiting 6s for Steam to come up..."
Start-Sleep -Seconds 6

Write-Host "  Launching SteamVR..."
Start-Process "steam://run/250820"
Write-Host "Done. Wait ~10 more seconds, then put on the headset."
