# Build the driver DLL. Output: driver_vrmotioncompensation/bin/x64/driver_00vrmotioncompensation.dll

$repo = Split-Path -Parent $PSScriptRoot
$msbuild = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\MSBuild.exe"

if (-not (Test-Path $msbuild)) {
    Write-Error "MSBuild not found. Install Visual Studio 2022 Build Tools with C++ workload."
    exit 1
}
if (-not (Test-Path "C:\local\boost_1_80_0")) {
    Write-Error @"
Boost 1.80 headers not found at C:\local\boost_1_80_0.
Download: https://archives.boost.io/release/1.80.0/source/boost_1_80_0.zip
Extract to C:\local\ so the boost\ headers are at C:\local\boost_1_80_0\boost\
"@
    exit 1
}

& $msbuild "$repo\driver_vrmotioncompensation\driver_vrmotioncompensation.vcxproj" `
    /p:Configuration=Release /p:Platform=x64 /p:SolutionDir="$repo\" /m /v:minimal /nologo

if ($LASTEXITCODE -eq 0) {
    Get-Item "$repo\driver_vrmotioncompensation\bin\x64\driver_00vrmotioncompensation.dll" |
        Select-Object FullName, Length, LastWriteTime
}
