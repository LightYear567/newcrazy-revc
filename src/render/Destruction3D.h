#pragma once

#include "common.h"

class CEntity;
struct CColModel;

// Runtime destruction of the static map: explosions carve a spherical bite out of
// whatever building (or terrain tile) they hit, rebuild that one entity's geometry
// and collision, and throw the removed triangles away as debris.
//
// The map is shared geometry: every instance of a model points at the same
// RpGeometry and the same CColModel. Nothing here ever writes into those. A damaged
// entity gets its own carved geometry (set on its own RpAtomic) and its own copy of
// the colmodel (returned through CEntity::GetColModel), which is why a hole in one
// hotel does not open in every hotel on the map.
//
// State is session-only: it lives on the entity plus this module's registry and is
// never written by the save code. CGame::ShutDown / ShutDownForRestart calls
// Shutdown(), which puts the original geometry back and frees everything, so leaving
// the level always returns the map to its pristine state.
class CDestruction3D
{
public:
	enum {
		// 64 held one building at a time plus a few rockets. A nuclear blast leaves
		// a hole in up to NUKE_MAX_CARVE (72) buildings across a 250 m ring, and every
		// carved entity needs an entry to keep its rebuilt geometry and the record
		// that the shell was replaced. 96 leaves room to spare.
		MAX_DAMAGED_ENTITIES = 96
	};

	// Level lifetime. Shutdown restores every carved entity; call it before
	// CWorld::ShutDown / CModelInfo::ShutDown.
	static void Init(void);
	static void Shutdown(void);

	// Per-frame debris simulation and drawing.
	static void Update(void);
	static void Render(void);
	static void ClearDebris(void);

	// Called after a generic explosion (CWorld::TriggerExplosion) and by the
	// nuclear bomb. Radius is the damage radius; carving is clamped internally.
	static void OnExplosion(const CVector &pos, float radius, float power);

	// What fired the blast that is about to be reported. CExplosion and the drone
	// know their own weapon type but CWorld::TriggerExplosion does not, so the two
	// call sites set it immediately before the call and OnExplosion consumes it.
	// Anything that does not set it is "other" -- grenades, barrels, car bombs.
	enum EBlastSource {
		BLAST_SOURCE_OTHER = 0,
		BLAST_SOURCE_RPG = 1,
		BLAST_SOURCE_DRONE = 2
	};
	static void SetBlastSource(int32 source);

	// The player died and respawned. Merged rubble models are temporary scenery:
	// they are dropped here, and the buildings they replaced come back pristine.
	static void OnPlayerRespawn(void);

	// An entity is being re-modelled or deleted; drop its damage bookkeeping.
	static void ForgetEntity(CEntity *e);

	static bool HasCustomGeometry(const CEntity *e);
	static bool HasCustomCollision(const CEntity *e);

	static void DebugBlastAhead(void);
	static void DebugClear(void);
	static void DebugToggle(void);
	static void DebugStatus(void);
	// REVC_DESTRUCT_FARSPAWN=1: put ten large cut blocks at 2/5/8 km in front
	// of the camera so a take can prove the far-LOD visibility path.
	static void DebugSpawnFarProbe(void);

	// Debug menu bindings.
	static float ms_fDebugRadius;
	static bool ms_bEnabled;

	// REVC_DESTRUCTTEST=1: reuse the -watertest level-loading path, walk up to the
	// nearest building, blow a hole in it and let the screenshot schedule capture it.
	static void AutoTestProcess(void);

	static int32 GetDamagedCount(void);
	static int32 GetDebrisCount(void);
};
