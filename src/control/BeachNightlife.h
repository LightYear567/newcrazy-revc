#pragma once

#include "common.h"

class CPed;
class CVehicle;

// East Island event: the beach strip keeps its dense beachwear crowd, and the
// whole eastern landmass (Vice Beach, Starfish, Leaf Links, Prawn Island) gets a
// pavement crowd, heavy traffic, roadside parking and jaywalkers. Ambient
// entities in the region are kept alive out to 800 m, rendered out to 800 m, and
// are frozen (physics/collision off) beyond ~340 m until the player comes back.
class CBeachNightlife
{
public:
	static void Update(void);
	// Instanced 3D crowd for the 17,000 LOD records (runtime-rendered in-game ped
	// models); called after RenderScene.
	static void RenderCrowd(void);

	static bool IsActive(void) { return ms_bActive; }
	static bool IsPlayerInArea(void) { return ms_bInArea; }
	static bool IsPointInArea(const CVector &pos);

	// Interaction. A shot, a blast or a car can reach one of the 10,000 crowd
	// records that is currently an instanced mesh with no CPed behind it. These
	// promote the records the hit is about to touch, before the engine runs its
	// own line-of-sight or damage pass, so the normal ped code handles the hit.
	static void PromoteCrowdAlongRay(const CVector &from, const CVector &to, float radius, int32 maxPromotions);
	static void PromoteCrowdInRadius(const CVector &pos, float radius, int32 maxPromotions);
	// innerRadius > 0 restricts the pass to the shell (inner, radius], so the blast
	// can walk outwards with the shockwave without hitting the same record twice.
	static int32 ApplyNuclearBlast(const CVector &pos, float radius, float innerRadius = 0.0f);

	static bool ShouldKeepPed(CPed *ped);
	static bool ShouldKeepVehicle(CVehicle *veh);

	static int32 GetPedCapBonus(void);
	static int32 GetCarCapBonus(void);
	static int32 GetCarDensityFloor(void);
	static int32 PickEventCarModel(void);
	static bool ArePedsCapped(void);
	static bool AreCarsCapped(void);

private:
	static bool ms_bActive;
	static bool ms_bInArea;
};
