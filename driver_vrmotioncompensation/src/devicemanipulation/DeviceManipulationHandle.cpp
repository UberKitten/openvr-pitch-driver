#include "DeviceManipulationHandle.h"

#include "../driver/ServerDriver.h"
#include "../hooks/IVRServerDriverHost004Hooks.h"
#include "../hooks/IVRServerDriverHost005Hooks.h"

#include <cmath>

#undef WIN32_LEAN_AND_MEAN
#undef NOSOUND
#include <Windows.h>
// According to windows documentation mmsystem.h should be automatically included with Windows.h when WIN32_LEAN_AND_MEAN and NOSOUND are not defined
// But it doesn't work so I have to include it manually
#include <mmsystem.h>


namespace vrmotioncompensation
{
	namespace driver
	{
		DeviceManipulationHandle::DeviceManipulationHandle(const char* serial, vr::ETrackedDeviceClass eDeviceClass)
			: m_isValid(true), m_parent(ServerDriver::getInstance()), m_motionCompensationManager(m_parent->motionCompensation()), m_eDeviceClass(eDeviceClass), m_serialNumber(serial)
		{
		}

		void DeviceManipulationHandle::setValid(bool isValid)
		{
			m_isValid = isValid;
		}

		bool DeviceManipulationHandle::handlePoseUpdate(uint32_t& unWhichDevice, vr::DriverPose_t& newPose, uint32_t unPoseStructSize)
		{
			// BedderFuture-Static: apply hardcoded world rotation to every tracked
			// device pose (HMD, controllers, vive trackers). Skip lighthouses
			// (TrackingReference) — they don't go through this path normally, but be safe.
			// This intentionally bypasses OVRMC's original tracker-driven mode logic so
			// no IPC / overlay / reference device is required.
			if (m_eDeviceClass != vr::TrackedDeviceClass_TrackingReference
				&& newPose.poseIsValid
				&& newPose.result == vr::TrackingResult_Running_OK)
			{
				if (!m_firstPoseLogged.test_and_set(std::memory_order_acquire))
				{
					// First-pose record: full input pose snapshot so we have a baseline
					// to compare future recenter events against.
					LOG(INFO) << "[first-pose] device=" << m_serialNumber
						<< " openvrId=" << m_openvrId
						<< " class=" << (int)m_eDeviceClass
						<< " (1=HMD 2=Controller 3=GenericTracker 4=TrackingReference 5=DisplayRedirect)";
					LOG(INFO) << "  baseline qWorldFromDriverRotation = ("
						<< "w=" << newPose.qWorldFromDriverRotation.w
						<< " x=" << newPose.qWorldFromDriverRotation.x
						<< " y=" << newPose.qWorldFromDriverRotation.y
						<< " z=" << newPose.qWorldFromDriverRotation.z << ")";
					LOG(INFO) << "  baseline vecWorldFromDriverTranslation = ["
						<< newPose.vecWorldFromDriverTranslation[0] << ", "
						<< newPose.vecWorldFromDriverTranslation[1] << ", "
						<< newPose.vecWorldFromDriverTranslation[2] << "]";
					m_lastQWFD = newPose.qWorldFromDriverRotation;
					m_lastTWFD[0] = newPose.vecWorldFromDriverTranslation[0];
					m_lastTWFD[1] = newPose.vecWorldFromDriverTranslation[1];
					m_lastTWFD[2] = newPose.vecWorldFromDriverTranslation[2];
				}
				else
				{
					// Rotation drift: |q1 . q2| < cos(theta/2) means rotation difference > theta.
					// 0.9999 ~= theta of ~1.6 degrees — quiet under normal noise, loud on a recenter.
					const auto& q = newPose.qWorldFromDriverRotation;
					double dot = m_lastQWFD.w * q.w + m_lastQWFD.x * q.x
						+ m_lastQWFD.y * q.y + m_lastQWFD.z * q.z;
					if (std::abs(dot) < 0.9999)
					{
						// Convert dot to angle in degrees for human-readable log.
						// (Don't use std::min — Windows.h leaks a min() macro that clashes.)
						double clampedDot = std::abs(dot);
						if (clampedDot > 1.0) clampedDot = 1.0;
						double angleRad = 2.0 * std::acos(clampedDot);
						double angleDeg = angleRad * 180.0 / 3.14159265358979323846;
						LOG(INFO) << "[RECENTER] device=" << m_serialNumber
							<< " qWorldFromDriverRotation rotated by ~" << angleDeg << " deg"
							<< " | new=(w=" << q.w << " x=" << q.x << " y=" << q.y << " z=" << q.z << ")";
						m_lastQWFD = q;
					}
					// Translation drift: log if the world-from-driver origin moved > 10cm.
					double dx = m_lastTWFD[0] - newPose.vecWorldFromDriverTranslation[0];
					double dy = m_lastTWFD[1] - newPose.vecWorldFromDriverTranslation[1];
					double dz = m_lastTWFD[2] - newPose.vecWorldFromDriverTranslation[2];
					double dist2 = dx * dx + dy * dy + dz * dz;
					if (dist2 > 0.01)  // 0.1m squared
					{
						LOG(INFO) << "[RECENTER] device=" << m_serialNumber
							<< " vecWorldFromDriverTranslation shifted by " << std::sqrt(dist2) << " m"
							<< " | new=[" << newPose.vecWorldFromDriverTranslation[0]
							<< ", " << newPose.vecWorldFromDriverTranslation[1]
							<< ", " << newPose.vecWorldFromDriverTranslation[2] << "]";
						m_lastTWFD[0] = newPose.vecWorldFromDriverTranslation[0];
						m_lastTWFD[1] = newPose.vecWorldFromDriverTranslation[1];
						m_lastTWFD[2] = newPose.vecWorldFromDriverTranslation[2];
					}
				}

				m_motionCompensationManager.applyStaticOffset(newPose);
			}

			return true;
		}

		// THOMAS: This gets called by the IPC thread to set whether the device is a Reference Tracker, nothing, or a device to be MotionCompensated
		void DeviceManipulationHandle::setMotionCompensationDeviceMode(MotionCompensationDeviceMode DeviceMode)
		{
			m_deviceMode = DeviceMode;
		}
	} // end namespace driver
} // end namespace vrmotioncompensation