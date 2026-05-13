#include "MotionCompensationManager.h"

#include "DeviceManipulationHandle.h"
#include "../driver/ServerDriver.h"

#include <cmath>
#include <chrono>
#include <atomic>
#include <thread>
#include <mutex>
#include <fstream>
#include <string>
#include <Windows.h>
#include <boost/math/constants/constants.hpp>
#include <boost/interprocess/shared_memory_object.hpp>

// openvr-pitch-driver: world-pitch hotkeys (native, no external scripts needed).
//
// In OpenVR (+Y up, -Z forward), rotating world by -90 around X maps real ceiling (+Y)
// to virtual forward (-Z): exactly what we want for lying flat looking at ceiling.
// If the head is tilted 30 deg down from up (chin to chest), -60 is right.
//
// Hotkeys (registered globally for the duration of vrserver's lifetime):
//   F6  : pitch -5 deg
//   F7  : pitch +5 deg
//   F8  : pitch -1 deg (fine)
//   F9  : pitch +1 deg (fine)
//   F10 : reset to -90 (flat supine default)
//   F11 : toggle rotation off/on (off = 0; on = restore last non-zero value)
//
// RegisterHotKey ties hotkeys to the thread that registered them; when the driver
// is unloaded (vrserver exit) the thread dies and the OS automatically releases the
// hotkeys, so they only steal F6-F11 from other apps while SteamVR is actively running.
//
// Persistence: current pitch is saved to %LOCALAPPDATA%\openvr-pitch-driver\pitch.txt
// after every hotkey change and restored on driver init.
//
// Hotkey opt-out: if %LOCALAPPDATA%\openvr-pitch-driver\disable-hotkeys exists, the
// driver does not register any global hotkeys. Edit pitch.txt directly to change angle.
#define STATIC_PITCH_DEG_DEFAULT -90.0
#define LEGACY_PITCH_STATE_FILE "C:\\Users\\Public\\ovrmc-static-pitch.txt"

namespace {
	std::atomic<double> g_targetPitchDeg{ STATIC_PITCH_DEG_DEFAULT };
	std::atomic<double> g_lastNonZeroPitch{ STATIC_PITCH_DEG_DEFAULT };
	std::once_flag g_hotkeyThreadOnce;
	std::once_flag g_statsThreadOnce;

	// Read an env var via the SDL-safe variant (_dupenv_s) and return it as a
	// std::string. Empty string if unset. Caller does NOT need to free.
	std::string envSafe(const char* name) {
		char* buf = nullptr;
		size_t len = 0;
		if (_dupenv_s(&buf, &len, name) != 0 || buf == nullptr) return "";
		std::string val(buf);
		free(buf);
		return val;
	}

	// Resolve %LOCALAPPDATA%\openvr-pitch-driver, creating the directory if needed.
	// Returns empty string only if the environment is broken (no LOCALAPPDATA + no
	// USERPROFILE). Standard Windows app-config convention.
	std::string getConfigDir() {
		std::string base = envSafe("LOCALAPPDATA");
		if (base.empty()) {
			std::string up = envSafe("USERPROFILE");
			if (up.empty()) return "";
			base = up + "\\AppData\\Local";
		}
		std::string dir = base + "\\openvr-pitch-driver";
		CreateDirectoryA(dir.c_str(), NULL);  // no-op if exists
		return dir;
	}

	std::string getPitchFilePath() {
		std::string dir = getConfigDir();
		if (dir.empty()) return "";
		return dir + "\\pitch.txt";
	}

	// Marker file: if it exists, the driver does not register global hotkeys.
	// Lets users opt out of F6-F11 capture without rebuilding.
	bool hotkeysDisabledByUser() {
		std::string dir = getConfigDir();
		if (dir.empty()) return false;
		std::string flag = dir + "\\disable-hotkeys";
		DWORD attr = GetFileAttributesA(flag.c_str());
		return attr != INVALID_FILE_ATTRIBUTES;
	}

	// Persist the current pitch to disk. Atomic write via temp + MoveFileEx so the
	// driver never reads a partially-written file on subsequent loads.
	void savePitchToFile(double deg) {
		std::string path = getPitchFilePath();
		if (path.empty()) return;
		std::string tmpPath = path + ".tmp";
		{
			std::ofstream f(tmpPath);
			if (!f) return;
			f << deg << "\n";
		}
		MoveFileExA(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
	}

	// Load the persisted pitch from disk. Returns the default if the file is missing
	// or malformed. Also handles one-time migration from the legacy Public-folder
	// path used by older builds.
	double loadPitchFromFile() {
		std::string path = getPitchFilePath();
		if (!path.empty()) {
			std::ifstream f(path);
			double v;
			if (f && (f >> v)) {
				if (v > 180.0) v = 180.0;
				if (v < -180.0) v = -180.0;
				return v;
			}
		}
		// Migrate from legacy Public-folder location (older builds wrote here).
		std::ifstream legacy(LEGACY_PITCH_STATE_FILE);
		double v;
		if (legacy && (legacy >> v)) {
			if (v > 180.0) v = 180.0;
			if (v < -180.0) v = -180.0;
			LOG(INFO) << "Migrating pitch from legacy " << LEGACY_PITCH_STATE_FILE
				<< " -> " << path;
			savePitchToFile(v);
			return v;
		}
		return STATIC_PITCH_DEG_DEFAULT;
	}

	// Per-driver-process pose-call counter. Atomic increment from any thread that
	// runs through applyStaticOffset (one per pose-update thread).
	std::atomic<uint64_t> g_poseCallsTotal{ 0 };

	enum HKAction { HK_DELTA, HK_ABS, HK_TOGGLE };
	struct HK { int id; UINT mod; UINT vk; HKAction action; double param; const char* label; };

	void hotkeyThreadProc() {
		HK hotkeys[] = {
			{ 1, 0, VK_F6,  HK_DELTA,  -5.0, "F6 (-5 deg)"      },
			{ 2, 0, VK_F7,  HK_DELTA,  +5.0, "F7 (+5 deg)"      },
			{ 3, 0, VK_F8,  HK_DELTA,  -1.0, "F8 (-1 deg)"      },
			{ 4, 0, VK_F9,  HK_DELTA,  +1.0, "F9 (+1 deg)"      },
			{ 5, 0, VK_F10, HK_ABS,   -90.0, "F10 (reset -90)"  },
			{ 6, 0, VK_F11, HK_TOGGLE,  0.0, "F11 (toggle off/on)" },
		};

		for (auto& hk : hotkeys) {
			if (RegisterHotKey(NULL, hk.id, hk.mod, hk.vk)) {
				LOG(INFO) << "Hotkey registered: " << hk.label;
			} else {
				LOG(WARNING) << "Hotkey registration FAILED for " << hk.label
					<< " (Win32 err " << GetLastError() << "). Likely another app already grabbed it.";
			}
		}

		MSG msg;
		while (GetMessage(&msg, NULL, 0, 0) > 0) {
			if (msg.message != WM_HOTKEY) continue;
			for (auto& hk : hotkeys) {
				if ((int)msg.wParam != hk.id) continue;
				double cur = g_targetPitchDeg.load(std::memory_order_relaxed);
				double next = cur;
				switch (hk.action) {
				case HK_DELTA: next = cur + hk.param; break;
				case HK_ABS:   next = hk.param; break;
				case HK_TOGGLE:
					if (cur != 0.0) {
						g_lastNonZeroPitch.store(cur, std::memory_order_relaxed);
						next = 0.0;
						LOG(INFO) << "F11: rotation DISABLED (saved " << cur << " for restore)";
					} else {
						next = g_lastNonZeroPitch.load(std::memory_order_relaxed);
						LOG(INFO) << "F11: rotation RE-ENABLED -> " << next;
					}
					break;
				}
				if (next > 180.0) next = 180.0;
				if (next < -180.0) next = -180.0;
				// Remember the last non-zero so a subsequent F11-off can restore.
				if (hk.action != HK_TOGGLE && next != 0.0) {
					g_lastNonZeroPitch.store(next, std::memory_order_relaxed);
				}
				g_targetPitchDeg.store(next, std::memory_order_relaxed);
				// Persist so the next driver init (SteamVR restart) restores it.
				savePitchToFile(next);
				if (hk.action != HK_TOGGLE) {
					LOG(INFO) << hk.label << " -> pitch " << next << " deg";
				}
				break;
			}
		}
	}

	// openvr-pitch-driver: only host hotkey/stats threads when running inside
	// vrserver.exe. Steam.exe and vrwatchdog.exe also load this DLL to query driver
	// status, and they're long-lived processes — a hotkey thread started there would
	// own the F-keys forever, blocking the real vrserver-hosted driver from ever
	// registering them. Belt-and-suspenders with the lazy ServerDriver static.
	bool isInVrServerProcess() {
		wchar_t exePath[MAX_PATH] = { 0 };
		DWORD len = GetModuleFileNameW(NULL, exePath, MAX_PATH);
		if (len == 0 || len >= MAX_PATH) return false;
		// Case-insensitive endswith "vrserver.exe"
		std::wstring path(exePath);
		std::wstring needle = L"vrserver.exe";
		if (path.length() < needle.length()) return false;
		std::wstring tail = path.substr(path.length() - needle.length());
		for (auto& c : tail) c = (wchar_t)towlower(c);
		return tail == needle;
	}

	void startHotkeyThreadOnce() {
		std::call_once(g_hotkeyThreadOnce, []() {
			if (!isInVrServerProcess()) {
				LOG(INFO) << "Skipping hotkey thread (host process is not vrserver.exe)";
				return;
			}
			if (hotkeysDisabledByUser()) {
				LOG(INFO) << "Hotkey thread disabled by user: "
					<< getConfigDir() << "\\disable-hotkeys exists. "
					<< "Edit pitch.txt directly to change angle.";
				return;
			}
			std::thread t(hotkeyThreadProc);
			t.detach();
		});
	}

	// Periodic stats thread: every 5 seconds, log total pose call rate and current pitch.
	// Catches whether Revive's pose poll rate explodes when Space Explorers loads.
	void statsThreadProc() {
		uint64_t prev = 0;
		auto prevTime = std::chrono::steady_clock::now();
		while (true) {
			std::this_thread::sleep_for(std::chrono::seconds(5));
			uint64_t now = g_poseCallsTotal.load(std::memory_order_relaxed);
			auto t = std::chrono::steady_clock::now();
			double dtSec = std::chrono::duration<double>(t - prevTime).count();
			uint64_t delta = now - prev;
			double rate = (dtSec > 0) ? (delta / dtSec) : 0.0;
			LOG(INFO) << "[stats] pose calls: " << rate << "/sec over last " << dtSec
				<< "s (" << delta << " in window, " << now << " total) | pitch="
				<< g_targetPitchDeg.load(std::memory_order_relaxed) << " deg";
			prev = now;
			prevTime = t;
		}
	}

	void startStatsThreadOnce() {
		std::call_once(g_statsThreadOnce, []() {
			if (!isInVrServerProcess()) {
				// Don't spam the log with 0-call stats from non-vrserver hosts.
				return;
			}
			std::thread t(statsThreadProc);
			t.detach();
		});
	}
}

// driver namespace
namespace vrmotioncompensation
{
	namespace driver
	{
		MotionCompensationManager::MotionCompensationManager(ServerDriver* parent) : m_parent(parent)
		{
			// openvr-pitch-driver: restore last-used pitch from disk before the hotkey
			// thread starts (so any F-keys pressed immediately after startup operate
			// on the correct base value).
			double savedDeg = loadPitchFromFile();
			g_targetPitchDeg.store(savedDeg, std::memory_order_relaxed);
			if (savedDeg != 0.0) {
				g_lastNonZeroPitch.store(savedDeg, std::memory_order_relaxed);
			}
			LOG(INFO) << "Restored pitch: " << savedDeg << " deg (from " << getPitchFilePath() << ")";

			// openvr-pitch-driver: launch the global F-key listener thread (no-op if disabled by user).
			startHotkeyThreadOnce();
			startStatsThreadOnce();

			// openvr-pitch-driver: broadened catch to swallow any exception (boost or
			// otherwise — incl. SEH-mapped exceptions on /EHa). The static-offset hack
			// doesn't need the IPC shared memory at all, so failure here is non-fatal:
			// the driver still applies the rotation just fine.
			try
			{
				_shdmem = { boost::interprocess::open_or_create, "OVRMC_MMFv1", boost::interprocess::read_write, 4096 };
				_region = { _shdmem, boost::interprocess::read_write };

				_Poffset = static_cast<MMFstruct_OVRMC_v1*>(_region.get_address());
				if (_Poffset) { *_Poffset = _Offset; }
				LOG(INFO) << "Shared memory OVRMC_MMFv1 created";
			}
			catch (boost::interprocess::interprocess_exception& e)
			{
				LOG(ERROR) << "boost::interprocess::interprocess_exception creating shared memory. Error code " << e.get_error_code();
				_Poffset = nullptr;
			}
			catch (...)
			{
				LOG(ERROR) << "Unknown exception creating shared memory; IPC disabled (not needed for static offset).";
				_Poffset = nullptr;
			}
		}

		// THOMAS: Don't reset the values if we're adding multiple MC devices? -> Should be fine if we add them all in short succession.
		// THOMAS TODO: Do we need to keep track of multiple McDeviceID's?
		bool MotionCompensationManager::setMotionCompensationMode(MotionCompensationMode Mode, int McDevice, int RtDevice)
		{
			if (Mode == MotionCompensationMode::ReferenceTracker)
			{
				_RefPoseValid = false;
				_RefPoseValidCounter = 0;
				_ZeroPoseValid = false;
				_Enabled = true;

				setAlpha(_Samples);
			}
			else
			{
				_Enabled = false;
			}

			_McDeviceID = McDevice;
			_RtDeviceID = RtDevice;
			_Mode = Mode;

			return true;
		}

		void MotionCompensationManager::setNewMotionCompensatedDevice(int MCdevice)
		{
			_McDeviceID = MCdevice;
		}

		void MotionCompensationManager::setNewReferenceTracker(int RTdevice)
		{
			_RtDeviceID = RTdevice;
			_RefPoseValid = false;
			_ZeroPoseValid = false;
		}

		void MotionCompensationManager::setAlpha(uint32_t samples)
		{
			_Samples = samples;
			_Alpha = 2.0 / (1.0 + (double)samples);
		}

		void MotionCompensationManager::setZeroMode(bool setZero)
		{
			_SetZeroMode = setZero;

			_zeroVec(_RefVel);
			_zeroVec(_RefRotVel);
			_zeroVec(_RefAcc);
			_zeroVec(_RefRotAcc);
		}

		void MotionCompensationManager::setOffsets(MMFstruct_OVRMC_v1 offsets)
		{
			//_Offset.Translation = offsets.Translation;
			//_Offset.Rotation = offsets.Rotation;
			_Offset = offsets;
			*_Poffset = _Offset;

			// Add the translation offset to the zero pose.
			if (_ZeroPoseValid) {
				LOG(DEBUG) << "Received offsets, updating Zero Pose. ";
				_ZeroLock.lock();
				_ZeroPos.v[0] = _OrigZeroPos.v[0] + _Offset.Translation.v[0];
				_ZeroPos.v[1] = _OrigZeroPos.v[1] + _Offset.Translation.v[1];
				_ZeroPos.v[2] = _OrigZeroPos.v[2] + _Offset.Translation.v[2];
				LOG(DEBUG) << "OrigZeroPosX=" << _OrigZeroPos.v[0] << " OffsetX=" << _Offset.Translation.v[0] << " ZeroPosX=" << _ZeroPos.v[0];
				LOG(DEBUG) << "OrigZeroPosY=" << _OrigZeroPos.v[1] << " OffsetY=" << _Offset.Translation.v[1] << " ZeroPosY=" << _ZeroPos.v[1];
				LOG(DEBUG) << "OrigZeroPosZ=" << _OrigZeroPos.v[2] << " OffsetZ=" << _Offset.Translation.v[2] << " ZeroPosZ=" << _ZeroPos.v[2];
				_ZeroLock.unlock();
			}
		}

		bool MotionCompensationManager::isZeroPoseValid()
		{
			return _ZeroPoseValid;
		}

		void MotionCompensationManager::resetZeroPose()
		{
			_ZeroPoseValid = false;
		}

		void MotionCompensationManager::setZeroPose(const vr::DriverPose_t& pose)
		{
			// convert pose from driver space to app space
			vr::HmdQuaternion_t tmpConj = vrmath::quaternionConjugate(pose.qWorldFromDriverRotation);

			// Save zero points
			_ZeroLock.lock();
			_ZeroPos = vrmath::quaternionRotateVector(pose.qWorldFromDriverRotation, tmpConj, pose.vecPosition, false) + pose.vecWorldFromDriverTranslation;
			LOG(INFO) << "ZeroPos set to x: " << _ZeroPos.v[0] << " y: " << _ZeroPos.v[1] << " z: " << _ZeroPos.v[2];
			_ZeroRot = pose.qWorldFromDriverRotation * pose.qRotation;
			LOG(INFO) << "ZeroRot Quaternion set to w: " << _ZeroPos.v[0] << " x: " << _ZeroPos.v[1] << " y: " << _ZeroPos.v[2] << " z: " << _ZeroPos.v[3];

			_ZeroPoseValid = true;
			_OrigZeroPos.v[0] = _ZeroPos.v[0];
			_OrigZeroPos.v[1] = _ZeroPos.v[1];
			_OrigZeroPos.v[2] = _ZeroPos.v[2];
			_ZeroLock.unlock();
		}

		// THOMAS: This function only applies to the reference tracker device.
		// It gets called by the DeviceManipulationHandle if the MotionCompensationDeviceMode::ReferenceTracker flag is set for this device.
		void MotionCompensationManager::updateRefPose(const vr::DriverPose_t& pose)
		{
			// From https://github.com/ValveSoftware/driver_hydra/blob/master/drivers/driver_hydra/driver_hydra.cpp Line 835:
			// "True acceleration is highly volatile, so it's not really reasonable to
			// extrapolate much from it anyway.  Passing it as 0 from any driver should
			// be fine."

			// Line 832:
			// "The trade-off here is that setting a valid velocity causes the controllers
			// to jitter, but the controllers feel much more "alive" and lighter.
			// The jitter while stationary is more annoying than the laggy feeling caused
			// by disabling velocity (which effectively disables prediction for rendering)."
			// That means that we have to calculate the velocity to not interfere with the prediction for rendering

			// Oculus devices do use acceleration. It also seems that the HMD uses theses values for render-prediction

			vr::HmdVector3d_t Filter_vecPosition = { 0, 0, 0 };
			vr::HmdVector3d_t Filter_vecVelocity = { 0, 0, 0 };
			vr::HmdVector3d_t Filter_vecAcceleration = { 0, 0, 0 };
			vr::HmdVector3d_t Filter_vecAngularVelocity = { 0, 0, 0 };
			vr::HmdVector3d_t Filter_vecAngularAcceleration = { 0, 0, 0 };
			vr::HmdVector3d_t RotEulerFilter = { 0, 0, 0 };

			vr::HmdQuaternion_t tmpConj = vrmath::quaternionConjugate(pose.qWorldFromDriverRotation);

			// Get current time in microseconds and convert it to seconds
			long long now = std::chrono::duration_cast <std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
			double tdiff = (double)(now - _RefTrackerLastTime) / 1.0E6 + (pose.poseTimeOffset - _RefTrackerLastPose.poseTimeOffset);

			// Position
			// Add a exponential median average filter
			if (_Samples >= 2)
			{
				// ----------------------------------------------------------------------------------------------- //
				// ----------------------------------------------------------------------------------------------- //
				// Position
				Filter_vecPosition.v[0] = DEMA(pose.vecPosition[0], 0);
				Filter_vecPosition.v[1] = DEMA(pose.vecPosition[1], 1);
				Filter_vecPosition.v[2] = DEMA(pose.vecPosition[2], 2);

				// ----------------------------------------------------------------------------------------------- //
				// ----------------------------------------------------------------------------------------------- //
				// Velocity and acceleration
				if (!_SetZeroMode)
				{
					Filter_vecVelocity.v[0] = vecVelocity(tdiff, Filter_vecPosition.v[0], _RefTrackerLastPose.vecPosition[0]);
					Filter_vecVelocity.v[1] = vecVelocity(tdiff, Filter_vecPosition.v[1], _RefTrackerLastPose.vecPosition[1]);
					Filter_vecVelocity.v[2] = vecVelocity(tdiff, Filter_vecPosition.v[2], _RefTrackerLastPose.vecPosition[2]);

					Filter_vecAcceleration.v[0] = vecAcceleration(tdiff, Filter_vecVelocity.v[0], _RefTrackerLastPose.vecVelocity[0]);
					Filter_vecAcceleration.v[1] = vecAcceleration(tdiff, Filter_vecVelocity.v[1], _RefTrackerLastPose.vecVelocity[1]);
					Filter_vecAcceleration.v[2] = vecAcceleration(tdiff, Filter_vecVelocity.v[2], _RefTrackerLastPose.vecVelocity[2]);
				}
			}
			else
			{
				_copyVec(Filter_vecPosition, pose.vecPosition);
				_copyVec(Filter_vecVelocity, pose.vecVelocity);
			}

			// convert pose from driver space to app space
			_RefLock.lock();
			_RefPos = vrmath::quaternionRotateVector(pose.qWorldFromDriverRotation, tmpConj, Filter_vecPosition, false) + pose.vecWorldFromDriverTranslation;
			_RefLock.unlock();

			// ----------------------------------------------------------------------------------------------- //
			// ----------------------------------------------------------------------------------------------- //
			// Rotation
			if (_LpfBeta <= 0.9999)
			{
				// 1st stage
				_Filter_rotPosition[0] = lowPassFilterQuaternion(pose.qRotation, _Filter_rotPosition[0]);

				// 2nd stage
				_Filter_rotPosition[1] = lowPassFilterQuaternion(_Filter_rotPosition[0], _Filter_rotPosition[1]);


				vr::HmdVector3d_t RotEulerFilter = toEulerAngles(_Filter_rotPosition[1]);

				if (!_SetZeroMode)
				{
					Filter_vecAngularVelocity.v[0] = rotVelocity(tdiff, RotEulerFilter.v[0], _RotEulerFilterOld.v[0]);
					Filter_vecAngularVelocity.v[1] = rotVelocity(tdiff, RotEulerFilter.v[1], _RotEulerFilterOld.v[1]);
					Filter_vecAngularVelocity.v[2] = rotVelocity(tdiff, RotEulerFilter.v[2], _RotEulerFilterOld.v[2]);

					Filter_vecAngularAcceleration.v[0] = vecAcceleration(tdiff, Filter_vecAngularVelocity.v[0], _RefTrackerLastPose.vecAngularVelocity[0]);
					Filter_vecAngularAcceleration.v[1] = vecAcceleration(tdiff, Filter_vecAngularVelocity.v[1], _RefTrackerLastPose.vecAngularVelocity[1]);
					Filter_vecAngularAcceleration.v[2] = vecAcceleration(tdiff, Filter_vecAngularVelocity.v[2], _RefTrackerLastPose.vecAngularVelocity[2]);
				}
			}
			else
			{
				_Filter_rotPosition[1] = pose.qRotation;

				_copyVec(Filter_vecAngularVelocity, pose.vecAngularVelocity);
				_copyVec(Filter_vecAngularAcceleration, pose.vecAngularAcceleration);
			}

			// calculate orientation difference and its inverse
			vr::HmdQuaternion_t poseWorldRot = pose.qWorldFromDriverRotation * _Filter_rotPosition[1];
			_RefLock.lock();
			_ZeroLock.lock();
			_RefRot = poseWorldRot * vrmath::quaternionConjugate(_ZeroRot);
			_RefRotInv = vrmath::quaternionConjugate(_RefRot);
			_ZeroLock.unlock();
			_RefLock.unlock();

			if (!_SetZeroMode)
			{
				// Convert velocity and acceleration values into app space
				_RefVelLock.lock();
				_RefVel = vrmath::quaternionRotateVector(pose.qWorldFromDriverRotation, tmpConj, Filter_vecVelocity, false);
				_RefRotVel = vrmath::quaternionRotateVector(pose.qWorldFromDriverRotation, tmpConj, Filter_vecAngularVelocity, false);

				_RefAcc = vrmath::quaternionRotateVector(pose.qWorldFromDriverRotation, tmpConj, Filter_vecAcceleration, false);
				_RefRotAcc = vrmath::quaternionRotateVector(pose.qWorldFromDriverRotation, tmpConj, Filter_vecAngularAcceleration, false);
				_RefVelLock.unlock();
			}

			// ----------------------------------------------------------------------------------------------- //
			// ----------------------------------------------------------------------------------------------- //
			// Wait 100 frames before setting reference pose to valid
			if (_RefPoseValidCounter > 100)
			{
				_RefPoseValid = true;
			}
			else
			{
				_RefPoseValidCounter++;
			}

			// Save last rotation and pose
			_RotEulerFilterOld = RotEulerFilter;
			_RefTrackerLastPose = pose;
		}

		// THOMAS: This gets called by the DeviceManipulationHandle if the device is to be compensated (MotionCompensationDeviceMode::MotionCompensated flag is set)
		// The calculations get written to the pose variable directly, which is passed by reference from the ServerDriver.
		bool MotionCompensationManager::applyMotionCompensation(vr::DriverPose_t& pose)
		{
			if (_Enabled && _ZeroPoseValid && _RefPoseValid)
			{
				// All filter calculations are done within the function for the reference tracker, because the HMD position is updated 3x more often.
				// Convert pose from driver space to app space
				vr::HmdQuaternion_t tmpConj = vrmath::quaternionConjugate(pose.qWorldFromDriverRotation);
				vr::HmdVector3d_t poseWorldPos = vrmath::quaternionRotateVector(pose.qWorldFromDriverRotation, tmpConj, pose.vecPosition, false) + pose.vecWorldFromDriverTranslation;

				// Do motion compensation
				vr::HmdQuaternion_t poseWorldRot = pose.qWorldFromDriverRotation * pose.qRotation;
				_RefLock.lock();
				_ZeroLock.lock();
				vr::HmdVector3d_t compensatedPoseWorldPos = _ZeroPos + vrmath::quaternionRotateVector(_RefRot, _RefRotInv, poseWorldPos - _RefPos, true);
				_ZeroLock.unlock();
				vr::HmdQuaternion_t compensatedPoseWorldRot = _RefRotInv * poseWorldRot;
				_RefLock.unlock();

				// Translate the motion ref Velocity / Acceleration values into driver space and directly subtract them
				if (_SetZeroMode)
				{
					_zeroVec(pose.vecVelocity);
					_zeroVec(pose.vecAcceleration);
					_zeroVec(pose.vecAngularVelocity);
					_zeroVec(pose.vecAngularAcceleration);
				}
				else
				{
					// Translate the motion ref Velocity / Acceleration values into driver space and directly subtract them
					_RefVelLock.lock();
					vr::HmdVector3d_t tmpPosVel = vrmath::quaternionRotateVector(pose.qWorldFromDriverRotation, tmpConj, _RefVel, true);
					pose.vecVelocity[0] -= tmpPosVel.v[0];
					pose.vecVelocity[1] -= tmpPosVel.v[1];
					pose.vecVelocity[2] -= tmpPosVel.v[2];

					vr::HmdVector3d_t tmpRotVel = vrmath::quaternionRotateVector(pose.qWorldFromDriverRotation, tmpConj, _RefRotVel, true);
					pose.vecAngularVelocity[0] -= tmpRotVel.v[0];
					pose.vecAngularVelocity[1] -= tmpRotVel.v[1];
					pose.vecAngularVelocity[2] -= tmpRotVel.v[2];

					vr::HmdVector3d_t tmpPosAcc = vrmath::quaternionRotateVector(pose.qWorldFromDriverRotation, tmpConj, _RefAcc, true);
					pose.vecAcceleration[0] -= tmpPosAcc.v[0];
					pose.vecAcceleration[1] -= tmpPosAcc.v[1];
					pose.vecAcceleration[2] -= tmpPosAcc.v[2];

					vr::HmdVector3d_t tmpRotAcc = vrmath::quaternionRotateVector(pose.qWorldFromDriverRotation, tmpConj, _RefRotAcc, true);
					pose.vecAngularAcceleration[0] -= tmpRotAcc.v[0];
					pose.vecAngularAcceleration[1] -= tmpRotAcc.v[1];
					pose.vecAngularAcceleration[2] -= tmpRotAcc.v[2];
					_RefVelLock.unlock();
				}


				// convert back to driver space
				pose.qRotation = tmpConj * compensatedPoseWorldRot;
				vr::HmdVector3d_t adjPoseDriverPos = vrmath::quaternionRotateVector(pose.qWorldFromDriverRotation, tmpConj, compensatedPoseWorldPos - pose.vecWorldFromDriverTranslation, true);
				_copyVec(pose.vecPosition, adjPoseDriverPos.v);
			}
			return true;
		}

		// openvr-pitch-driver: unconditional world-space rotation.
		// Left-multiplies qWorldFromDriverRotation by a fixed pitch quaternion R, and
		// rotates vecWorldFromDriverTranslation by R. Everything in driver-space
		// (vecPosition, qRotation, velocities, accelerations) is preserved, so the
		// world-space pose of the device rotates by exactly R.
		//
		// Math sketch:
		//   worldPos = qWFD.rotate(vecPosition) + vecWFD_T
		//   newWorldPos = R.rotate(qWFD.rotate(vecPosition)) + R.rotate(vecWFD_T)
		//               = (R * qWFD).rotate(vecPosition) + R.rotate(vecWFD_T)
		//   worldRot = qWFD * qRotation
		//   newWorldRot = (R * qWFD) * qRotation
		// So: new qWFD = R * old qWFD, new vecWFD_T = R.rotate(old vecWFD_T).
		void MotionCompensationManager::applyStaticOffset(vr::DriverPose_t& pose)
		{
			g_poseCallsTotal.fetch_add(1, std::memory_order_relaxed);

			const double deg = g_targetPitchDeg.load(std::memory_order_relaxed);
			// Fast-out when rotation is disabled (F11 toggle off). Skips quaternion math
			// and pose-struct writes entirely so the driver path is ~free.
			if (deg == 0.0) return;

			// Recompute the quaternion each call. sin/cos are cheap and this avoids the
			// torn-read risk of caching a 16-byte struct across threads.
			const vr::HmdQuaternion_t R = vrmath::quaternionFromRotationX(
				deg * boost::math::constants::pi<double>() / 180.0
			);

			pose.qWorldFromDriverRotation = R * pose.qWorldFromDriverRotation;

			vr::HmdVector3d_t t = {
				pose.vecWorldFromDriverTranslation[0],
				pose.vecWorldFromDriverTranslation[1],
				pose.vecWorldFromDriverTranslation[2]
			};
			vr::HmdVector3d_t tRot = vrmath::quaternionRotateVector(R, t);
			pose.vecWorldFromDriverTranslation[0] = tRot.v[0];
			pose.vecWorldFromDriverTranslation[1] = tRot.v[1];
			pose.vecWorldFromDriverTranslation[2] = tRot.v[2];
		}

		void MotionCompensationManager::runFrame()
		{
			/*if (_Offset.Flags_1 & (1 << FLAG_ENABLE_MC) && _Mode == MotionCompensationMode::Disabled)
			{

			}
			else if (!(_Offset.Flags_1 & (1 << FLAG_ENABLE_MC)) && _Mode == MotionCompensationMode::ReferenceTracker)
			{
				setMotionCompensationMode(MotionCompensationMode::ReferenceTracker, -1, -1);
			}*/
		}

		double MotionCompensationManager::vecVelocity(double time, const double vecPosition, const double Old_vecPosition)
		{
			double NewVelocity = 0.0;

			if (time != (double)0.0)
			{
				NewVelocity = (vecPosition - Old_vecPosition) / time;
			}

			return NewVelocity;
		}

		double MotionCompensationManager::vecAcceleration(double time, const double vecVelocity, const double Old_vecVelocity)
		{
			double NewAcceleration = 0.0;

			if (time != (double)0.0)
			{
				NewAcceleration = (vecVelocity - Old_vecVelocity) / time;
			}

			return NewAcceleration;
		}

		double MotionCompensationManager::rotVelocity(double time, const double vecAngle, const double Old_vecAngle)
		{
			double NewVelocity = 0.0;

			if (time != (double)0.0)
			{
				NewVelocity = (1 - angleDifference(vecAngle, Old_vecAngle)) / time;
			}

			return NewVelocity;
		}

		// Low Pass Filter for 3d Vectors
		double MotionCompensationManager::DEMA(const double RawData, int Axis)
		{
			_Filter_vecPosition[0].v[Axis] += _Alpha * (RawData - _Filter_vecPosition[1].v[Axis]);
			_Filter_vecPosition[1].v[Axis] += _Alpha * (_Filter_vecPosition[0].v[Axis] - _Filter_vecPosition[1].v[Axis]);
			return 2 * _Filter_vecPosition[0].v[Axis] - _Filter_vecPosition[1].v[Axis];
		}

		// Low Pass Filter for 3d Vectors
		vr::HmdVector3d_t MotionCompensationManager::LPF(const double RawData[3], vr::HmdVector3d_t SmoothData)
		{
			vr::HmdVector3d_t RetVal;

			RetVal.v[0] = SmoothData.v[0] - (_LpfBeta * (SmoothData.v[0] - RawData[0]));
			RetVal.v[1] = SmoothData.v[1] - (_LpfBeta * (SmoothData.v[1] - RawData[1]));
			RetVal.v[2] = SmoothData.v[2] - (_LpfBeta * (SmoothData.v[2] - RawData[2]));

			return RetVal;
		}

		// Low Pass Filter for 3d Vectors
		vr::HmdVector3d_t MotionCompensationManager::LPF(vr::HmdVector3d_t RawData, vr::HmdVector3d_t SmoothData)
		{
			vr::HmdVector3d_t RetVal;

			RetVal.v[0] = SmoothData.v[0] - (_LpfBeta * (SmoothData.v[0] - RawData.v[0]));
			RetVal.v[1] = SmoothData.v[1] - (_LpfBeta * (SmoothData.v[1] - RawData.v[1]));
			RetVal.v[2] = SmoothData.v[2] - (_LpfBeta * (SmoothData.v[2] - RawData.v[2]));

			return RetVal;
		}

		// Low Pass Filter for quaternion
		vr::HmdQuaternion_t MotionCompensationManager::lowPassFilterQuaternion(vr::HmdQuaternion_t RawData, vr::HmdQuaternion_t SmoothData)
		{
			return slerp(SmoothData, RawData, _LpfBeta);
		}

		// Spherical Linear Interpolation for Quaternions
		vr::HmdQuaternion_t MotionCompensationManager::slerp(vr::HmdQuaternion_t q1, vr::HmdQuaternion_t q2, double lambda)
		{
			vr::HmdQuaternion_t qr;

			double dotproduct = q1.x * q2.x + q1.y * q2.y + q1.z * q2.z + q1.w * q2.w;

			// if q1 and q2 are the same, we can return either of the values
			if (dotproduct >= 1.0 || dotproduct <= -1.0)
			{
				return q1;
			}

			double theta, st, sut, sout, coeff1, coeff2;

			// algorithm adapted from Shoemake's paper
			lambda = lambda / 2.0;

			theta = (double)acos(dotproduct);
			if (theta < 0.0) theta = -theta;

			st = (double)sin(theta);
			sut = (double)sin(lambda * theta);
			sout = (double)sin((1 - lambda) * theta);
			coeff1 = sout / st;
			coeff2 = sut / st;

			qr.x = coeff1 * q1.x + coeff2 * q2.x;
			qr.y = coeff1 * q1.y + coeff2 * q2.y;
			qr.z = coeff1 * q1.z + coeff2 * q2.z;
			qr.w = coeff1 * q1.w + coeff2 * q2.w;


			//Normalize
			double norm = sqrt(qr.x * qr.x + qr.y * qr.y + qr.z * qr.z + qr.w * qr.w);
			qr.x /= norm;
			qr.y /= norm;
			qr.z /= norm;

			return qr;
		}

		// Convert Quaternion to Euler Angles in Radians
		vr::HmdVector3d_t MotionCompensationManager::toEulerAngles(vr::HmdQuaternion_t q)
		{
			vr::HmdVector3d_t angles;

			// roll (x-axis rotation)
			double sinr_cosp = 2 * (q.w * q.x + q.y * q.z);
			double cosr_cosp = 1 - 2 * (q.x * q.x + q.y * q.y);
			angles.v[0] = std::atan2(sinr_cosp, cosr_cosp);

			// pitch (y-axis rotation)
			double sinp = 2 * (q.w * q.y - q.z * q.x);

			if (std::abs(sinp) >= 1)
			{
				angles.v[1] = std::copysign(boost::math::constants::pi<double>() / 2, sinp); // use 90 degrees if out of range
			}
			else
			{
				angles.v[1] = std::asin(sinp);
			}

			// yaw (z-axis rotation)
			double siny_cosp = 2 * (q.w * q.z + q.x * q.y);
			double cosy_cosp = 1 - 2 * (q.y * q.y + q.z * q.z);
			angles.v[2] = std::atan2(siny_cosp, cosy_cosp);

			return angles;
		}

		// Returns the shortest difference between to angles
		const double MotionCompensationManager::angleDifference(double Raw, double New)
		{
			double diff = fmod((New - Raw + (double)180), (double)360) - (double)180;
			return diff < -(double)180 ? diff + (double)360 : diff;
		}

		vr::HmdVector3d_t MotionCompensationManager::transform(vr::HmdVector3d_t VecRotation, vr::HmdVector3d_t VecPosition, vr::HmdVector3d_t point)
		{
			// point is the user-input offset to the controller
			// VecRotation and VecPosition is the current reference-pose (Controller or input from Mover)
			vr::HmdQuaternion_t quat = vrmath::quaternionFromYawPitchRoll(VecRotation.v[0], VecRotation.v[1], VecRotation.v[2]);
			return transform(quat, VecPosition, point);
		}

		// Calculates the new coordinates of 'point', moved and rotated by VecRotation and VecPosition
		vr::HmdVector3d_t MotionCompensationManager::transform(vr::HmdQuaternion_t quat, vr::HmdVector3d_t VecPosition, vr::HmdVector3d_t point)
		{
			vr::HmdVector3d_t translation = vrmath::quaternionRotateVector(quat, VecPosition);

			return vrmath::quaternionRotateVector(quat, point) + translation;
		}

		// 
		vr::HmdVector3d_t MotionCompensationManager::transform(vr::HmdVector3d_t VecRotation, vr::HmdVector3d_t VecPosition, vr::HmdVector3d_t centerOfRotation, vr::HmdVector3d_t point)
		{
			// point is the user-input offset to the controller
			// VecRotation and VecPosition is the current rig-pose

			vr::HmdQuaternion_t quat = vrmath::quaternionFromYawPitchRoll(VecRotation.v[0], VecRotation.v[1], VecRotation.v[2]);

			double n1 = quat.x * 2.f;
			double n2 = quat.y * 2.f;
			double n3 = quat.z * 2.f;

			double _n4 = quat.x * n1;
			double _n5 = quat.y * n2;
			double _n6 = quat.z * n3;
			double _n7 = quat.x * n2;
			double _n8 = quat.x * n3;
			double _n9 = quat.y * n3;
			double _n10 = quat.w * n1;
			double _n11 = quat.w * n2;
			double _n12 = quat.w * n3;

			vr::HmdVector3d_t translation = {
				(1 - (_n5 + _n6)) * (VecPosition.v[0]) + (_n7 - _n12) * (VecPosition.v[1]) + (_n8 + _n11) * (VecPosition.v[2]),
				(_n7 + _n12) * (VecPosition.v[0]) + (1 - (_n4 + _n6)) * (VecPosition.v[1]) + (_n9 - _n10) * (VecPosition.v[2]),
				(_n8 - _n11) * (VecPosition.v[0]) + (_n9 + _n10) * (VecPosition.v[1]) + (1 - (_n4 + _n5)) * (VecPosition.v[2])
			};

			return {
				(1.0 - (_n5 + _n6)) * (point.v[0] - centerOfRotation.v[0]) + (_n7 - _n12) * (point.v[1] - centerOfRotation.v[1]) + (_n8 + _n11) * (point.v[2] - centerOfRotation.v[2]) + centerOfRotation.v[0] + translation.v[0],
				(_n7 + _n12) * (point.v[0] - centerOfRotation.v[0]) + (1.0 - (_n4 + _n6)) * (point.v[1] - centerOfRotation.v[1]) + (_n9 - _n10) * (point.v[2] - centerOfRotation.v[2]) + centerOfRotation.v[1] + translation.v[1],
				(_n8 - _n11) * (point.v[0] - centerOfRotation.v[0]) + (_n9 + _n10) * (point.v[1] - centerOfRotation.v[1]) + (1.0 - (_n4 + _n5)) * (point.v[2] - centerOfRotation.v[2]) + centerOfRotation.v[2] + translation.v[2]
			};
		}
	}
}