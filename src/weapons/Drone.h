#pragma once

#include "common.h"

class CPlane;
class CEntity;

// Camera-designated airliner strike. The player marks a building with the
// camera; an airliner is placed at 5 km altitude on a random bearing around the
// mark, cruises level and dives onto it at a random 60-90 degree angle. The
// whole flight is timed to ten seconds at triple the old speed profile. Impact
// uses the normal CPlane break-up path, pins half of the hull chunks to the
// target, bounces the other half and runs a 15 s burning/smoke field.
class CDrone
{
public:
	static void Initialise();
	static void Shutdown();
	static void Update();

	// Ray from the centre of the current camera view; records the hit point and
	// calls the airliner. Returns false when nothing was hit or no plane could
	// be spawned, in which case the shot costs no ammo.
	static bool Designate();

	// Same camera-centre ray, exposed so the artillery designator can mark a
	// point exactly like the drone does (8000 m, building-model fallback).
	static bool AcquireCameraMark(CVector &point, CVector &normal, bool &modelRay);

	// Same mark, but sends ten airliners onto points scattered inside a 50 m
	// disc around it. The salvos are staggered so the ten blasts do not all
	// detonate in the same frame.
	static bool DesignateRain();

	// Debug/test entry point that skips the camera ray and rains on a known
	// world position.
	static bool DebugRainAt(const CVector &target);

	// Called from CPlane::ProcessControl on the impact frame so the break-up and
	// blast run inside the normal world update, not before it.
	static void OnDroneImpact(CPlane *plane, const CVector &pos);

	static void DebugStrikeAtCrosshair();
	static void DebugCancelAll();
	static void LogStage(const char *stage);

	// Screen-bottom countdown, drawn from CHud::Draw.
	static void DrawHud();

	// Debug test camera. While a single strike is running, or during the short
	// post-impact freeze, the game's main camera is moved behind the airliner
	// (and then left looking at the marked point). Toggled from the "Drone"
	// debug menu; player input and the world update are not redirected.
	static void UpdateTestCamera();
	static bool ms_bTestCamEnabled;

	// Shared GDI countdown texture helpers; the artillery reuses the same look.
	static void CreateCountdownTexture(RwTexture **texture, int32 *width, int32 *height,
	                                   const wchar_t *text);
	static void DrawCountdownTexture(RwTexture *texture, int32 width, int32 height);

private:
	enum {
		DRONE_MAX_STRIKES = 12,
		DRONE_RAIN_COUNT = 10,
		DRONE_RAIN_BURN_DURATION_MS = 6000,
		DRONE_RAIN_BURN_TICK_MS = 1000,
		DRONE_RAIN_WRECK_LIFETIME_MS = 60000,
		DRONE_DAMAGE_DELAY_MS = 250,
		DRONE_PATH_SAMPLES = 256,
		DRONE_WRECK_LIFETIME_MS = 60000,
		DRONE_BURN_DURATION_MS = 15000,
		DRONE_BURN_TICK_MS = 500,
	};

	struct Strike
	{
		CPlane *m_pPlane;
		CVector m_vecStart;
		CVector m_vecDiveStart;
		CVector m_vecTarget;
		CVector m_vecImpactNormal;
		float m_fCruiseLength;
		float m_fDiveLength;
		float m_aArcLength[DRONE_PATH_SAMPLES + 1];
		float m_aTimeToEnd[DRONE_PATH_SAMPLES + 1];
		float m_fTotalLength;
		float m_fTravelled;
		float m_fTimeToImpact;
		uint32 m_nDetonateTime;
		uint32 m_nBurnEndTime;
		uint32 m_nNextBurnFxTime;
		uint32 m_nBurnTicks;
		uint32 m_nNextAttitudeLog;
		uint32 m_nDamageDueTime;
		CVector m_vecBurnCenter;
		CVector m_vecDamagePos;
		bool m_bDetonated;
		bool m_bDetonationPending;
		bool m_bBurning;
		bool m_bDamagePending;
		bool m_bRain;		// one of the ten light-weight rain hulls
		bool m_bIgnoreCollision;	// mark came from the model ray: no collision shell to hit
	};

	static bool AcquireMark();
	static bool LaunchStrike(const CVector &target);
	static bool LaunchStrikeAt(const CVector &target, const CVector &impactNormal, bool ignoreCollision, float flightTime, bool rain);
	static bool LaunchRain(const CVector &target, const CVector &impactNormal, bool ignoreCollision);
	static Strike *FindStrike(CPlane *plane);
	static Strike *FindFeedStrike();
	static void BuildPath(Strike &strike);
	static CVector PointAtDistance(const Strike &strike, float dist);
	static float PathFraction(const Strike &strike);
	static float SpeedAt(float f);
	static float TimeToEndAt(const Strike &strike, float f);
	static void ApplyBlast(Strike &strike, const CVector &pos);
	static void ApplyBlastDamage(Strike &strike);
	static int DamageVehicles(const CVector &pos, CEntity *culprit, int maxCount, float radius);
	static void UpdateBurn(Strike &strike, uint32 now);
	static void SpawnBurnFx(const Strike &strike);

	static void CreateHudTexture(int seconds);
	static void DestroyHudTexture();

	static Strike ms_aStrikes[DRONE_MAX_STRIKES];
	static CVector ms_vecMark;
	static bool ms_bHasMark;

	static RwTexture *ms_pHudTexture;
	static int32 ms_nHudTextureWidth;
	static int32 ms_nHudTextureHeight;
	static int32 ms_nHudLastSeconds;

	static int32 ms_nTestCamStrike;
	static bool ms_bTestCamHold;
	static uint32 ms_nTestCamHoldEnd;
	static CVector ms_vecTestCamHoldPos;
	static CVector ms_vecTestCamHoldAt;
	static CVector ms_vecTestCamLastPos;
	static bool ms_bTestCamLastPosValid;
};
