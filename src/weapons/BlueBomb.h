#pragma once

#include "common.h"

// The blue bomb: a projectile drawn with the grenade model that opens a
// translucent blue sphere where its fuse runs out. The sphere expands at
// 50 m/s up to a 300 m radius, then shrinks at 50 m/s and disappears. Every
// ped caught inside loses health continuously, whether the sphere is
// expanding or shrinking. Any number of spheres can exist at once.
class CBlueBomb
{
public:
	static void Initialise();
	static void Shutdown();
	static void Update();
	static void Render();

	static void Start(const CVector &center);

private:
	enum
	{
		BLUEBOMB_DAMAGE_INTERVAL_MS = 250,
		BLUEBOMB_INITIAL_CAPACITY = 8,
	};

	struct Zone
	{
		bool m_bActive;
		bool m_bShrinking;
		CVector m_vecCenter;
		float m_fRadius;
		uint32 m_nNextDamageTime;
	};

	static void DamageZone(Zone &zone, uint32 now);
	static void ReserveZones(int32 count);

	static Zone *ms_pZones;
	static int32 ms_nNumZones;
	static int32 ms_nCapacity;
};
