#include "driver/ServerDriver.h"
#include "driver/WatchdogProvider.h"


#define HMD_DLL_EXPORT extern "C" __declspec( dllexport )


// openvr-pitch-driver: previously, ServerDriver/WatchdogProvider were global instances
// constructed at static-init time. ServerDriver's ctor creates a Boost.Interprocess named
// shared memory ("OVRMC_MMFv1"), and if that throws while the loader lock is held
// (DLL_PROCESS_ATTACH), the DLL fails with ERROR_DLL_INIT_FAILED (1114) and SteamVR
// refuses to load it. Newer SteamVR (2.x) hits this path; older versions tolerated it.
// Move construction into function-local statics so they initialize on first call to
// HmdDriverFactory, AFTER DLL load is complete and the loader lock is released.
HMD_DLL_EXPORT void* HmdDriverFactory(const char* pInterfaceName, int* pReturnCode)
{
	LOG(TRACE) << "HmdDriverFactory( " << pInterfaceName << " )";
	// openvr-pitch-driver: lazy-construct each provider INDEPENDENTLY. Previously both
	// statics were declared together, so any caller (including steam.exe's hardware
	// probe and vrwatchdog) would co-construct ServerDriver — starting a hotkey
	// thread inside long-lived processes that own F6-F11 across SteamVR restarts.
	// Now Steam asking only for IVRWatchdogProvider gets just WatchdogProvider.
	if (std::strcmp(vr::IServerTrackedDeviceProvider_Version, pInterfaceName) == 0)
	{
		static vrmotioncompensation::driver::ServerDriver serverDriver;
		return &serverDriver;
	}
	else if (std::strcmp(vr::IVRWatchdogProvider_Version, pInterfaceName) == 0)
	{
		static vrmotioncompensation::driver::WatchdogProvider watchdogProvider;
		return &watchdogProvider;
	}
	if (pReturnCode)
	{
		*pReturnCode = vr::VRInitError_Init_InterfaceNotFound;
	}
	return nullptr;
}
