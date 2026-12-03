#pragma once

#include "common.h"

class CProjectile;

// Guided rocket launcher.
//
// The weapon fires a normal rocket projectile (WEAPONTYPE_GUIDEDROCKET), but
// while it is in the air the player flies it with the mouse: no aim button, no
// sight. Mouse deltas are queued and executed at the airframe's turn rate, so
// the missile answers a flick over a few frames instead of snapping around.
// The main camera rides behind the missile for the whole flight so the player
// can see where it is going.
class CGuidedRocket
{
public:
	static void Initialise();
	static void Shutdown();

	// Steering and cruise speed. Runs from CWeapon::UpdateWeapons, i.e. before
	// CWorld::Process, so the new heading is integrated in the same frame.
	static void Update();

	// Frame override for the main camera. Must run right after
	// TheCamera.Process, exactly like CDrone::UpdateTestCamera.
	static void UpdateCamera();

	// Called by CProjectileInfo::AddProjectile when a guided rocket is fired.
	static void TrackLaunch(int32 slot);

	// Launch speed in m_vecMoveSpeed units (metres per 1/50 s frame).
	static float LaunchSpeed();

	// True while a missile this player fired is still in the air.
	static bool HasLiveMissile();

	// Where the missile is and where it is about to be. CStreaming keeps the
	// collision sectors around the player only, so a missile crossing the map
	// would fly through geometry that is no longer resident; these two points
	// are published as extra "keep this loaded" positions for the flight.
	static bool GetCollisionPoints(CVector &at, CVector &ahead);

	// Auto-test hook: queue a turn request in degrees, as if the mouse moved.
	static void TestSteer(float yawDeg, float pitchDeg);

	// Debug tuning, exposed in the debug menu.
	static float ms_fCamGap;	// gap between the missile's tail and the camera, metres
	static float ms_fCamUp;		// how far the camera rides above the missile, metres
	static bool ms_bChaseCam;	// turn the chase camera off to fly it from the sight
	static float ms_fYawSens;	// degrees of turn per mouse count
	static float ms_fPitchSens;
	static bool ms_bInvertPitch;	// true: mouse up = nose down (flight-stick style)
};
