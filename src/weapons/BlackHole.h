#pragma once

#include "common.h"

class CEntity;

// Black hole grenade: a thrown grenade that opens a three-metre dark sphere
// instead of exploding. Every hole pulls NPCs and vehicles inside 3d (9 m) in
// at a fixed speed and swallows them at the event horizon, lives ten seconds,
// and may exist in unlimited numbers.
//
// Holes attract each other with a Newtonian 1/r^2 pull, so several of them
// organise themselves into a multi-star system that orbits its common
// barycentre. Two holes that touch merge into a single, larger hole whose
// radius follows the summed volume.
class CBlackHole
{
public:
	static void Initialise();
	static void Shutdown();
	static void Update();
	static void Render();
	static void DrawHud();

	// Opens one hole at the given world position. Never fails, never recycles
	// an older hole: the array grows instead.
	static void Spawn(const CVector &pos);

	static int32 GetActiveCount();

	// Debug menu entries.
	static void DebugSpawnAtCrosshair();
	static void DebugSpawnCluster(int32 count);
	static void DebugMergeTest();
	static void DebugClearAll();

private:
	enum
	{
		BLACKHOLE_INITIAL_CAPACITY = 8,
		BLACKHOLE_RING_SEGMENTS = 48,
	};

	struct Hole
	{
		bool m_bActive;
		CVector m_vecPos;
		CVector m_vecVel;	// XY orbital velocity; Z is the hover spring
		float m_fVelZ;
		float m_fRadius;
		float m_fMass;
		float m_fLifeLeft;
		float m_fSpin;
		float m_fFlash;		// merge flash countdown, seconds
		uint32 m_nSwallowedPeds;
		uint32 m_nSwallowedVehicles;
	};

	static void ReserveHoles(int32 count);
	static Hole *FindFreeSlot();
	static bool GetBarycentre(CVector &centre, float &totalMass);
	static void ApplyGravity(float timeStep);
	static void Integrate(float timeStep);
	static void MergeTouching();
	static void PullEntities(float timeStep);
	static void SwallowVehicle(CEntity *entity);
	static void RenderHole(const Hole &hole);
	static void DestroyHudTexture();

	static Hole *ms_pHoles;
	static int32 ms_nNumHoles;
	static int32 ms_nCapacity;
	static bool ms_bAutoTestDone;

	static RwTexture *ms_pHudTexture;
	static int32 ms_nHudTextureWidth;
	static int32 ms_nHudTextureHeight;
	static int32 ms_nHudLastCount;
	static int32 ms_nHudLastSeconds;
};
