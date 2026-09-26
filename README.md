# openvr-pitch-driver

Use SteamVR while lying down. Rotates the entire virtual world by a configurable pitch
angle so a head facing the ceiling reads to applications as facing forward.

Designed as an accessibility tool for anyone who can't or doesn't want to use VR
upright — but useful for anyone who'd rather watch a 360° film from bed. Works with
any lighthouse-tracked headset (Valve Index, HTC Vive family, Pimax with Vive
trackers, etc.). Tested on Valve Index + Knuckles + SteamVR 2.15.

No reference tracker or extra hardware required. Just hotkeys.

## What it does

Most VR experiences are built for standing or seated-upright users. When you're
lying flat on your back, the headset's "forward" direction is pointing at the
ceiling — applications then render whatever is *above* the player avatar (often
the sky, or nothing useful). This driver inserts a rotation into the SteamVR pose
pipeline so the application sees a forward-looking headset regardless of your
actual body orientation. The result: you can watch a 360° film, explore SteamVR
Home, or use any other lighthouse-tracked SteamVR app while supine.

Hotkeys (F6-F11) let you tune the rotation angle live without restarting SteamVR.
Your preferred angle is saved to disk and restored on every subsequent SteamVR
launch.

## Quick install

1. Download the latest release zip from
   [Releases](../../releases)
2. Right-click the zip → Properties → check "Unblock" → OK (Windows may flag the
   download as untrusted because it's not signed)
3. Extract the zip into a folder
4. Right-click `install.cmd` → **Run as administrator**. (Or just double-click —
   it will request elevation.)

The installer runs the upstream OpenVR-MotionCompensation v3.6.0 installer to
register the SteamVR driver scaffolding, then replaces the OVRMC driver DLL
with the patched build that does the static rotation.

Reversible: run `uninstall.cmd` to restore the original OVRMC DLL.

## Using it

Launch SteamVR normally. The driver applies a **-90° pitch rotation** by default
— what you want if you're flat on your back looking at the ceiling.

While SteamVR is running, the following keyboard shortcuts adjust the angle:

| Key | Action |
|---|---|
| **F6** | -5° (more pitch — useful if you're flatter than the default expected) |
| **F7** | +5° (less pitch — useful if you have a neck pillow or are partly inclined) |
| **F8** | -1° (fine adjust) |
| **F9** | +1° (fine adjust) |
| **F10** | Reset to -90° (full supine default) |
| **F11** | Toggle rotation off (0°) and back to your last setting |

The current angle persists to `%LOCALAPPDATA%\openvr-pitch-driver\pitch.txt`
(typically `C:\Users\<you>\AppData\Local\openvr-pitch-driver\pitch.txt`)
after every change. SteamVR restarts pick up your last value automatically.

For a typical neck-pillow setup, around **-60° to -70°** is comfortable. Start at
the default and use F7 to dial in.

### Disabling the hotkeys

If you'd rather the driver not capture F6-F11 globally — e.g., the keys
conflict with another app, or you just don't want any keyboard interception —
create an empty file at `%LOCALAPPDATA%\openvr-pitch-driver\disable-hotkeys`.
From PowerShell:

```powershell
New-Item -ItemType File -Path "$env:LOCALAPPDATA\openvr-pitch-driver\disable-hotkeys"
```

Restart SteamVR. The driver still applies the rotation, but no hotkeys are
registered. Change the angle by hand-editing `pitch.txt` (plain text, just a
number in degrees) and restarting SteamVR.

Delete the `disable-hotkeys` file to re-enable.

## Requirements

- Windows 10 or 11
- SteamVR (any modern 2.x version)
- A lighthouse-tracked headset (Valve Index, HTC Vive, Vive Pro, Pimax with
  lighthouses, etc.). Inside-out tracked headsets — Quest with PCVR via Link,
  Pico, WMR — may or may not work; if you try one please open an issue with
  your result.
- The base stations need line-of-sight to wherever you're going to lie down.
  This is usually fine if your bed is in the same room as your existing VR
  play area; verify by powering on the headset and confirming SteamVR shows
  it tracked from your lying-down position.

## Hotkey conflicts

If F6-F11 doesn't seem to do anything, another app is probably grabbing them
first. Common culprits:

- OVR Toolkit
- Stream Deck software
- Custom AutoHotkey scripts
- Some Logitech / Razer keyboard utilities

Check the driver log:
`C:\Program Files (x86)\Steam\steamapps\common\SteamVR\drivers\00vrmotioncompensation\bin\win64\driver_motioncompensation.log`

Lines like `Hotkey registration FAILED for F6 (-5 deg) (Win32 err 1409)` indicate
another app holds that key. Resolve the conflict by reconfiguring the other
app, or hand-edit `%LOCALAPPDATA%\openvr-pitch-driver\pitch.txt` directly
(plain text, just a number in degrees) and restart SteamVR.

## Known limitations

- **The Steam overlay (Shift+Tab) may appear tilted** in VR. SteamVR's own
  dashboard (system button on the controller) is unaffected. This is cosmetic;
  the underlying rotation works correctly. Caused by Steam's overlay renderer
  using an internal pose path that bypasses our driver hook.
- **Chaperone bounds rotate with the world** — the virtual "floor" ends up
  on a real-world wall. You'll probably want to disable chaperone in
  SteamVR Settings for bedrest use.
- **First launch with Revive** (for Oculus Rift games like Space Explorers,
  The Climb, Lone Echo, etc.) may have noticeable stutter as Revive's pose
  layer initializes. Subsequent launches are fine.
- **One-time Steam restart may be required** if you previously had another
  build of OVRMC installed. The installer warns you and offers to close
  Steam automatically.

## Building from source

See `AGENTS.md` for full developer notes. Short version:

```powershell
# Prereqs
# 1. Visual Studio 2022 Build Tools with C++ workload
# 2. Boost 1.80 headers at C:\local\boost_1_80_0\
#    Download: https://archives.boost.io/release/1.80.0/source/boost_1_80_0.zip

git clone https://github.com/UberKitten/openvr-pitch-driver.git
cd openvr-pitch-driver
.\scripts\build.ps1
```

Output: `driver_vrmotioncompensation\bin\x64\driver_00vrmotioncompensation.dll`

For iteration:

- `scripts\dev-rebuild-restart.ps1` — build, kill SteamVR, swap DLL, relaunch.
  Use this 95% of the time.
- `scripts\dev-rebuild-restart-deep.ps1` — same plus restart Steam.exe. Needed
  only when you change `HmdDriverFactory` or the thread-startup logic. See
  `AGENTS.md`.

## Reporting issues

Open an issue on this repo with:

- Headset model + controller model
- SteamVR version
- The `driver_motioncompensation.log` file (last ~200 lines is usually enough)
- What you were doing when the issue occurred

If the driver fails to load entirely (SteamVR works but no rotation): look in
`C:\Program Files (x86)\Steam\logs\vrserver.txt` for lines mentioning
`00vrmotioncompensation` — paste those too.

## License

GPL 3.0, inherited from upstream. Full text in `LICENSE`.

## Credit

This driver is built on years of prior open-source work:

- **[dschadu/OpenVR-MotionCompensation](https://github.com/dschadu/OpenVR-MotionCompensation)**
  — the original driver, written for motion-simulator rigs (rotating the world
  to compensate for moving cockpits). Without dschadu's hook architecture none
  of this would exist.
- **[tvangemert/OVRMC-BedderFuture](https://github.com/tvangemert/OVRMC-BedderFuture)**
  — research fork from the University of Copenhagen that added the
  world-rotation feature used in their CHI 2023 paper *"Towards a Bedder
  Future: A Study of Using Virtual Reality while Lying Down"* by van Gemert,
  Hornbæk, Knibbe, and Bergström
  ([doi:10.1145/3544548.3580963](https://doi.org/10.1145/3544548.3580963)).
  Their version required a Vive Tracker as a reference device; this fork
  swaps that out for a static configurable angle + hotkeys, removing the
  hardware requirement.

If this is useful to you in a research context, please cite the CHI paper —
it's the foundational work on lying-down VR.
