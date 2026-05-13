# openvr-pitch-driver — CLAUDE.md

Project-specific context for Claude Code (and humans) working on this driver.
Captured during the original implementation session — read this before making
non-trivial changes.

## What this is

A SteamVR/OpenVR driver that rotates the entire driver-to-world transform by a
configurable pitch angle. Originally derived from
[tvangemert/OVRMC-BedderFuture](https://github.com/tvangemert/OVRMC-BedderFuture)
(itself a fork of [dschadu/OpenVR-MotionCompensation](https://github.com/dschadu/OpenVR-MotionCompensation)
and the basis of the CHI 2023 paper *"Towards a Bedder Future: A Study of Using
Virtual Reality while Lying Down"*).

Distinguishing modifications vs. upstream BedderFuture:
- Applies a static rotation **unconditionally** — no Vive Tracker or reference
  device required
- Hotkeys (F6-F11) to adjust the angle live without restarting SteamVR
- Angle persisted to disk across SteamVR / system restarts
- Qt overlay subproject removed entirely (we don't need a UI)
- Works with current SteamVR (tested on 2.15.x)
- Fixes several bugs that prevented upstream BedderFuture from loading on
  modern SteamVR

## Build setup

- **MSVC v143** (Visual Studio 2022 Build Tools, C++14)
- **Boost 1.80 headers** expected at `C:\local\boost_1_80_0` (we only use
  header-only Boost components, but the include path must exist)
- **No Qt needed** — the original Qt-based overlay subproject is stripped
- **MinHook, OpenVR headers, easylogging++** vendored under `third-party/`
- **`BOOST_ALL_NO_LIB`** defined globally to defeat MSVC `#pragma comment(lib)`
  auto-link of non-header-only Boost libs (boost_timer, boost_chrono — we
  don't use them but their headers trigger auto-link)

Build via:
```powershell
& 'scripts/build.ps1'
```
Or directly:
```powershell
msbuild driver_vrmotioncompensation/driver_vrmotioncompensation.vcxproj `
  /p:Configuration=Release /p:Platform=x64 /p:SolutionDir=<repo-root>\ /m
```

`SolutionDir` MUST be passed when building outside a `.sln` — the vcxproj
references `$(SolutionDir)lib_vrmotioncompensation\include` etc. and would
otherwise default to the project dir (wrong).

Output: `driver_vrmotioncompensation/bin/x64/driver_00vrmotioncompensation.dll`

## Critical correctness invariants

### 1. Lazy static initialization in `HmdDriverFactory` is REQUIRED

Original upstream code:
```cpp
// driver_motioncompensation.cpp — DO NOT REVERT TO THIS PATTERN
vrmotioncompensation::driver::ServerDriver serverDriver;        // global ctor at static init
vrmotioncompensation::driver::WatchdogProvider watchdogProvider;
```

`ServerDriver`'s constructor (via `MotionCompensationManager`) calls
`boost::interprocess::shared_memory_object{open_or_create, "OVRMC_MMFv1", ...}`.
Under modern SteamVR's `LoadLibraryEx` path, anything that throws under the
DLL loader lock (Boost.Interprocess can throw `interprocess_exception` and may
internally hit SEH access violations under certain conditions) causes
**ERROR_DLL_INIT_FAILED (Win32 1114)** — SteamVR logs `Unable to load driver
... (1114)` and refuses to load. Older SteamVR (the version BedderFuture
shipped with) tolerated this.

Fix lives in `driver_motioncompensation.cpp` — declare each static **inside its
matching `if` branch**:

```cpp
HMD_DLL_EXPORT void* HmdDriverFactory(const char* pInterfaceName, int* pReturnCode) {
    if (std::strcmp(vr::IServerTrackedDeviceProvider_Version, pInterfaceName) == 0) {
        static vrmotioncompensation::driver::ServerDriver serverDriver;  // ← only here
        return &serverDriver;
    }
    else if (std::strcmp(vr::IVRWatchdogProvider_Version, pInterfaceName) == 0) {
        static vrmotioncompensation::driver::WatchdogProvider watchdogProvider;  // ← only here
        return &watchdogProvider;
    }
    if (pReturnCode) *pReturnCode = vr::VRInitError_Init_InterfaceNotFound;
    return nullptr;
}
```

Why **independent branches** matter (subtle): `steam.exe` itself loads this DLL
to query VR hardware status. It calls `HmdDriverFactory("IVRWatchdogProvider_Version")`.
If the two statics are declared together, both get co-constructed on first
flow-through — so Steam ends up constructing `ServerDriver` too, which starts
a hotkey thread inside the long-lived Steam process. That thread `RegisterHotKey`s
F6-F11 globally and the registrations survive every SteamVR restart, blocking
the real vrserver-hosted driver from ever registering its hotkeys. The phantom
driver in Steam also receives the WM_HOTKEY messages, so F-keys "appear to
not work" — they update a phantom pitch value that never reaches the rendering
pipeline.

### 2. Hotkey/stats threads must check the host process

Belt-and-suspenders with #1. `MotionCompensationManager.cpp` defines
`isInVrServerProcess()`:

```cpp
bool isInVrServerProcess() {
    wchar_t exePath[MAX_PATH] = {0};
    DWORD len = GetModuleFileNameW(NULL, exePath, MAX_PATH);
    // case-insensitive endswith "vrserver.exe"
    ...
}
```

`startHotkeyThreadOnce()` and `startStatsThreadOnce()` early-return if not in
`vrserver.exe`. This protects against any future regression where Steam or
vrwatchdog ends up constructing ServerDriver.

### 3. Pitch math: rotate `qWorldFromDriverRotation` by **-90°** around X

OpenVR convention: +Y up, -Z forward (right-handed). To map real-world
ceiling (driver +Y, what a supine user's headset faces) → virtual forward
(world -Z, what apps render as "in front of you"), the rotation around X must
be **-90°** (negative). The matrix for `R(-π/2)`:

```
| 1  0  0 |
| 0  0  1 |   applied to (0,1,0)  → (0,0,-1) ✓
| 0 -1  0 |
```

If world appears upside-down or you see the virtual floor instead of horizon,
the sign is wrong. The constant `STATIC_PITCH_DEG_DEFAULT` should remain
**negative**.

### 4. World rotation = left-multiply qWFD + rotate vecWFD_T

```cpp
pose.qWorldFromDriverRotation = R * pose.qWorldFromDriverRotation;       // left-multiply
// Rotate vecWorldFromDriverTranslation by R
vr::HmdVector3d_t t = {...};
vr::HmdVector3d_t tRot = vrmath::quaternionRotateVector(R, t);
pose.vecWorldFromDriverTranslation = tRot;
```

Driver-space fields (`vecPosition`, `qRotation`, velocities, accelerations) are
**not touched** — the runtime correctly transforms them via the new
world-from-driver pair. Touching them double-applies the rotation.

### 5. Skip `TrackingReference` devices

Lighthouses (`vr::TrackedDeviceClass_TrackingReference`, class 4) should never
have the rotation applied. They have absolute fixed poses set during room
setup. See the class-filter in `DeviceManipulationHandle::handlePoseUpdate`.

### 6. boost::timer and boost::chrono are NOT header-only

The upstream included `<boost/timer/timer.hpp>` and `<boost/chrono/chrono.hpp>`
in headers — these have `#pragma comment(lib, ...)` auto-link directives that
require pre-built libboost_timer / libboost_chrono. We don't have those
compiled, and we don't actually *use* boost::timer anywhere. The fix:

- Removed `#include <boost/timer/timer.hpp>` from
  `MotionCompensationManager.h` and `Debugger.h`
- Migrated `boost::chrono::high_resolution_clock` →
  `std::chrono::high_resolution_clock` (same API, header-only) in `Debugger.h`
- Set `BOOST_ALL_NO_LIB` preprocessor define project-wide as belt-and-suspenders

### 7. Windows.h leaks `min` / `max` macros

`DeviceManipulationHandle.cpp` includes `Windows.h` indirectly via `mmsystem.h`.
This breaks `std::min` / `std::max` syntactically. Workarounds:
- `(std::min)(a, b)` — parenthesized prevents macro substitution
- Or use a local clamp variable

Don't `#undef min` / `#undef max` at the top of the file because that could
hide bugs in legitimate Win32 calls that expect those macros.

## Pose hook architecture

Inherited from upstream OVRMC. Two interfaces hooked via MinHook:

- `IVRServerDriverHost005::TrackedDeviceAdded` (vtable slot 0) and
  `TrackedDevicePoseUpdated` (slot 1)
- `IVRServerDriverHost006::TrackedDeviceAdded` and `TrackedDevicePoseUpdated`

Whichever version the host driver (`driver_lighthouse.dll` for Vive/Index/Pimax)
uses, our hook intercepts the pose copy, dispatches via
`ServerDriver::hooksTrackedDevicePoseUpdated` → per-device
`DeviceManipulationHandle::handlePoseUpdate`. The handle locks in the API
version on first use (`_deviceVersionMap[deviceId]`) so a device's poses can't
be double-applied even if both 005 and 006 hooks happen to fire.

`handlePoseUpdate` calls `MotionCompensationManager::applyStaticOffset(pose)`
for all valid poses from non-TrackingReference devices. This is the actual
rotation site.

## Hotkey scheme (F6-F11)

| Key | Action |
|---|---|
| F6  | -5°  |
| F7  | +5°  |
| F8  | -1° (fine) |
| F9  | +1° (fine) |
| F10 | reset to `STATIC_PITCH_DEG_DEFAULT` (currently -90°) |
| F11 | toggle rotation off (0°) and back to last non-zero value |

Implementation in `MotionCompensationManager.cpp::hotkeyThreadProc()`. Uses
`RegisterHotKey(NULL, id, 0, VK_F6)` etc. from a dedicated thread running a
`GetMessage` loop. Thread is detached and lives for the vrserver process
lifetime. The OS releases all hotkey registrations on thread exit (process
termination).

Bare F-keys may conflict with other apps that have global hotkeys (OVR Toolkit,
Stream Deck, custom AHK scripts, etc.). Conflicts show up as `Hotkey
registration FAILED for F<N> (Win32 err 1409)` in the driver log. Fix:
change to modifier+F-key combos in `hotkeyThreadProc` (e.g., MOD_ALT). Or
have the user reconfigure the conflicting app.

## Persistence

The current pitch is written to `%LOCALAPPDATA%\openvr-pitch-driver\pitch.txt`
(typically `C:\Users\<you>\AppData\Local\openvr-pitch-driver\pitch.txt`) on
every hotkey change. Atomic write via tempfile + `MoveFileExA` with
`MOVEFILE_REPLACE_EXISTING`. Loaded at `MotionCompensationManager` ctor.

Path resolution: `_dupenv_s("LOCALAPPDATA")` with a fallback to
`%USERPROFILE%\AppData\Local`. Directory auto-created on first save.

**Legacy migration**: older builds wrote to `C:\Users\Public\ovrmc-static-pitch.txt`.
`loadPitchFromFile()` checks the legacy path if the new one is missing and
migrates the value via `savePitchToFile()`. Driver log records this on the
session it happens. Old Public file is left in place — users can delete
manually.

Users can hand-edit the new file to set an exact value (especially useful
when hotkeys are disabled — see next section).

## Hotkey opt-out

Some users may not want F6-F11 captured globally while SteamVR is running.
Toggle off by creating an empty marker file:

```powershell
New-Item -ItemType File -Path "$env:LOCALAPPDATA\openvr-pitch-driver\disable-hotkeys"
```

`startHotkeyThreadOnce()` checks `hotkeysDisabledByUser()` before spawning the
listener thread. To re-enable, delete the file. Takes effect on next SteamVR
restart.

When disabled, change the pitch by hand-editing pitch.txt and restarting
SteamVR — the driver doesn't live-reload the file.

## Diagnostic logging

`easylogging++` writes to:
```
C:\Program Files (x86)\Steam\steamapps\common\SteamVR\drivers\
  00vrmotioncompensation\bin\win64\driver_motioncompensation.log
```

Key event signatures (`grep` patterns):

| Pattern | Meaning |
|---|---|
| `Hotkey registered: F\d` | Hotkey grabbed successfully |
| `Hotkey registration FAILED .* err 1409` | Conflict; another app owns this key |
| `Restored pitch from \S+: -?\d+ deg` | Angle loaded at startup |
| `\[first-pose\] device=` | First pose seen from each device (incl. virtual ones) |
| `\[stats\] pose calls: ` | Every 5s, host driver pose rate (sanity / smoke) |
| `\[RECENTER\] device=.*qWorldFromDriverRotation rotated by` | World transform changed |
| `F\d+ \(.*\) -> pitch -?\d+` | User pressed a hotkey, here's the new value |

Trace logging is disabled in `dllmain.cpp` to keep log size sane. Enable
trace there if you need per-pose tracing during deep debugging.

## Build / install workflow

End users use `scripts/install.cmd` from the release zip (see `README.md`).
Developers iterate with:

| Script | Use case |
|---|---|
| `scripts/build.ps1` | Just build the DLL |
| `scripts/dev-rebuild-restart.ps1` | Rebuild → kill SteamVR → swap DLL → relaunch SteamVR. **Use 95% of the time.** |
| `scripts/dev-rebuild-restart-deep.ps1` | Same + also restarts Steam.exe. Needed only when you change `HmdDriverFactory` or thread-init logic — otherwise Steam still holds the old DLL with old behavior. |

## When deep restart is required

Use `dev-rebuild-restart-deep.ps1` after changing any of:

- `driver_motioncompensation.cpp` (`HmdDriverFactory`)
- `isInVrServerProcess()`
- `startHotkeyThreadOnce` / `startStatsThreadOnce`
- Static initialization order or anything else that runs during DLL load

Steam.exe loads our DLL when querying VR hardware and keeps it resident; only
killing Steam will unload it.

## Known issues / non-goals

- **Steam overlay (Shift+Tab) appears tilted in VR.** Confirmed via extensive
  logging that this is NOT caused by a recenter event — the input pose stream
  is stable. Steam's overlay renderer uses an internal pose path that bypasses
  our hook. Cosmetic only; SteamVR's own dashboard (system button) is
  unaffected. Not currently fixable from driver-side without significantly
  more invasive changes.
- **First Revive launch may stutter** as Revive's pose-translation layer
  warms up. Subsequent launches are fine.
- **Lighthouse line-of-sight to bed required** — outside the driver's control;
  the user must place base stations such that the headset and controllers
  remain in tracking volume while lying down.
- **Chaperone bounds rotate with the world** since they're defined in
  driver-space. The virtual "floor" ends up on a wall in real space. Users
  may want to disable chaperone in SteamVR Settings for bedrest use.

## License & attribution

GPL 3.0 — inherited from upstream and required by it.

Credit chain:
- [dschadu/OpenVR-MotionCompensation](https://github.com/dschadu/OpenVR-MotionCompensation)
  — original motion-compensation driver for VR sim rigs
- [tvangemert/OVRMC-BedderFuture](https://github.com/tvangemert/OVRMC-BedderFuture)
  — research fork that added world rotation and controller compensation;
  basis of the CHI 2023 paper *Towards a Bedder Future: A Study of Using
  Virtual Reality while Lying Down* (van Gemert, Hornbæk, Knibbe, Bergström)
  — [doi:10.1145/3544548.3580963](https://doi.org/10.1145/3544548.3580963)
