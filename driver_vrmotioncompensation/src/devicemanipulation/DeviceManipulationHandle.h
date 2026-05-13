#pragma once

#include <openvr_driver.h>
#include <vrmotioncompensation_types.h>
#include <atomic>
#include "../hooks/common.h"


// driver namespace
namespace vrmotioncompensation
{
	namespace driver
	{
		// forward declarations
		class ServerDriver;
		class InterfaceHooks;
		class MotionCompensationManager;


		// Stores manipulation information about an Open VR device
		class DeviceManipulationHandle
		{
		private:
			bool m_isValid = false;
			ServerDriver* m_parent;
			MotionCompensationManager& m_motionCompensationManager;
			vr::ETrackedDeviceClass m_eDeviceClass = vr::TrackedDeviceClass_Invalid;
			uint32_t m_openvrId = vr::k_unTrackedDeviceIndexInvalid;
			std::string m_serialNumber;
			// openvr-pitch-driver: log the first pose update from each device so we can
			// see what (and when) third-party drivers like Revive register pose-emitting
			// devices. Atomic + fetch_or pattern so we never log twice from racing threads.
			std::atomic_flag m_firstPoseLogged = ATOMIC_FLAG_INIT;
			// Cached input pose's qWorldFromDriverRotation / vecWorldFromDriverTranslation.
			// Used to detect SteamVR/Revive recenter events (changes in driver->world transform).
			// Not strictly thread-safe (poses can in theory arrive from multiple threads), but
			// races just cause a duplicate or missed log entry, not corruption.
			vr::HmdQuaternion_t m_lastQWFD = { 1.0, 0.0, 0.0, 0.0 };
			double m_lastTWFD[3] = { 0.0, 0.0, 0.0 };

			std::shared_ptr<InterfaceHooks> m_serverDriverHooks;

			MotionCompensationDeviceMode m_deviceMode = MotionCompensationDeviceMode::Default;

		public:
			DeviceManipulationHandle(const char* serial, vr::ETrackedDeviceClass eDeviceClass);

			bool isValid() const
			{
				return m_isValid;
			}

			void setValid(bool isValid);

			vr::ETrackedDeviceClass deviceClass() const
			{
				return m_eDeviceClass;
			}

			uint32_t openvrId() const
			{
				return m_openvrId;
			}

			void setOpenvrId(uint32_t id)
			{
				m_openvrId = id;
			}

			const std::string& serialNumber()
			{
				return m_serialNumber;
			}

			void setServerDriverHooks(std::shared_ptr<InterfaceHooks> hooks)
			{
				m_serverDriverHooks = hooks;
			}

			MotionCompensationDeviceMode getDeviceMode() const
			{
				return m_deviceMode;
			}

			void setMotionCompensationDeviceMode(MotionCompensationDeviceMode DeviceMode);

			bool handlePoseUpdate(uint32_t& unWhichDevice, vr::DriverPose_t& newPose, uint32_t unPoseStructSize);

			//vr::HmdVector3d_t ToEulerAngles(vr::HmdQuaternion_t q);
		};
	} // end namespace driver
} // end namespace vrmotioncompensation