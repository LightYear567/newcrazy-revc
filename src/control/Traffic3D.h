#pragma once

#include "common.h"

class CVector;
class CVehicle;

// Whole-map background traffic for the 1000 m aerial view.
//
// The engine only keeps a few hundred real CAutomobiles alive around the player,
// which is not enough to fill every road when the camera is a kilometre above
// the city. Traffic3D therefore simulates a separate pool of lightweight
// records along the complete car path graph and draws them as instanced copies
// of the real vehicle DFFs. The records are handed over to real CAutomobiles
// near the player, and on demand when a shot or explosion is about to land on
// one, so close traffic and anything the player hits is a fully interactive
// vehicle. The virtual layer fades out where the real handoff takes over, so
// the two never show up as duplicates.
//
// Bodies are drawn with one instanced draw per material; the head/tail lights
// are a second instanced pass of additive camera-facing glow quads. All the
// per-frame work is a few thousand transforms and two uploads, so the cost
// scales with the GPU rather than with game logic.
class Traffic3D
{
public:
	// Called once per game frame from CGame::Process.
	static void Update(void);
	// Called after the scene has been rendered; the depth buffer is used to
	// occlude bodies and light glows behind buildings.
	static void Render(void);

	static void Shutdown(void);

	static int32 GetVisibleCars(void);
	static int32 GetLightCount(void);
	static int32 GetDrawCalls(void);
	static int32 GetPromotedCount(void);
	// Diagnostics for the bullet/vehicle collision probe.
	static int32 DebugPromotionCap(void);
	static int32 DebugPromoteBudget(void);

	// Weapon/explosion hooks: turn the virtual records the effect is about to
	// hit into real CAutomobiles before the engine's damage/collision pass.
	static void PromoteAlongRay(const CVector &from, const CVector &to, float radius, int32 maxPromotions);
	static void PromoteInRadius(const CVector &pos, float radius, int32 maxPromotions);
	// innerRadius > 0 restricts the pass to the shell (inner, radius]; see the same
	// parameter on CBeachNightlife::ApplyNuclearBlast.
	static int32 ApplyNuclearBlast(const CVector &pos, float radius, float innerRadius = 0.0f);
	// Keeps a promoted car from being culled while it is still our handoff.
	static bool ShouldKeepVehicle(CVehicle *veh);
	// Called from CCarCtrl::UpdateCarOnRails. When the vehicle belongs to a
	// promoted record, place and move it straight from that record and return
	// true, so the path-node AI cannot re-route, scan traffic or rewrite the
	// curve timing underneath the handoff.
	static bool DrivePromotedCar(CVehicle *veh);
};
